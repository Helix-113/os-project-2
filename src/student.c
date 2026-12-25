#define _POSIX_C_SOURCE 200809L
#include "lab.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>


int queue_init(Queue *q,size_t capacity){

    if (!q || capacity == 0 || capacity > SIZE_MAX / sizeof(Record)) return -1;
    memset(q, 0, sizeof *q);
    
    q->items[0] = malloc(capacity * sizeof(Record));
    q->items[1] = malloc(capacity * sizeof(Record));
    if (!q->items[0] || !q->items[1]) goto fail_mem;
    if (pthread_mutex_init(&q->lock, NULL)) goto fail_mem;
    if (pthread_cond_init(&q->not_empty, NULL)) goto fail_lock;
    if (pthread_cond_init(&q->not_full, NULL)) goto fail_empty;
    q->capacity = capacity;
    return 0;
fail_empty:
    pthread_cond_destroy(&q->not_empty);
fail_lock:
    pthread_mutex_destroy(&q->lock);
fail_mem:
    free(q->items[0]);
    free(q->items[1]);
    q->items[0] = q->items[1] = NULL;
    return -1;

}
int queue_push(Queue *q,const Record *r){

    int lane = strncmp(r->severity, "ERROR", sizeof r->severity) == 0 ||
               strncmp(r->severity, "WARN", sizeof r->severity) == 0;
    pthread_mutex_lock(&q->lock);
    while (!q->closed && q->count == q->capacity)
        pthread_cond_wait(&q->not_full, &q->lock);
    if (q->closed) {
        pthread_mutex_unlock(&q->lock);
        return 0;
    }
    size_t tail = q->head[lane] + q->lane_count[lane];
    if (tail >= q->capacity) tail -= q->capacity;
    q->items[lane][tail] = *r;
    q->lane_count[lane]++;
    q->count++;
    q->accepted++;
    if (q->count > q->peak) q->peak = q->count;
    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->lock);
    return 1;

}
int queue_pop(Queue *q,Record *r){

    pthread_mutex_lock(&q->lock);
    while (q->count == 0 && !q->closed)
        pthread_cond_wait(&q->not_empty, &q->lock);
    if (q->count == 0) { /* closed and drained */
        pthread_mutex_unlock(&q->lock);
        return 0;
    }
   
    int lane;
    if (q->lane_count[1] && (q->lane_count[0] == 0 || q->high_streak < HIGH_BURST)) {
        lane = 1;
        q->high_streak++;
    } else {
        lane = 0;
        q->high_streak = 0;
    }
    *r = q->items[lane][q->head[lane]];
    if (++q->head[lane] == q->capacity) q->head[lane] = 0;
    q->lane_count[lane]--;
    q->count--;
    pthread_cond_signal(&q->not_full);
    pthread_mutex_unlock(&q->lock);
    return 1;

}
void queue_close(Queue *q){

    pthread_mutex_lock(&q->lock);
    q->closed = 1;
    pthread_cond_broadcast(&q->not_empty);
    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->lock);

}
void queue_destroy(Queue *q){

    if (!q || !q->items[0]) return; 
    pthread_cond_destroy(&q->not_full);
    pthread_cond_destroy(&q->not_empty);
    pthread_mutex_destroy(&q->lock);
    free(q->items[0]);
    free(q->items[1]);
    q->items[0] = q->items[1] = NULL;

}
int engine_init(Engine *e,Clock clock,void *arg){

    if (!e) return -1;
    memset(e, 0, sizeof *e);
    e->clock = clock ? clock : monotonic_ns;
    e->clock_arg = arg;
    for (int i = 0; i < MAX_SERVERS; i++) {
        if (pthread_mutex_init(&e->lock[i], NULL)) {
            while (--i >= 0) pthread_mutex_destroy(&e->lock[i]);
            return -1;
        }
    }
    return 0;

}

static int rule_update(Rule *r,unsigned k,int64_t t){

    const int64_t window = 10 * NS, quiet = 60 * NS;
    if (k == 0 || k > sizeof r->recent / sizeof r->recent[0]) return 0;
  
    if (r->count > k) r->count = k;
    if (r->count == k) {
        memmove(&r->recent[0], &r->recent[1], (k - 1) * sizeof r->recent[0]);
        r->recent[k - 1] = t;
    } else {
        r->recent[r->count++] = t;
    }
    
    if (r->count < k || t - r->recent[0] >= window) return 0;
    if (r->has_alert && t - r->last_alert < quiet) {
        r->suppressed++;
        return 0;
    }
    r->has_alert = 1;
    r->last_alert = t;
    r->alerts++;
    return 1;

}
void engine_process(Engine *e,const Record *r){

    if (r->server < 1 || r->server > MAX_SERVERS) return;
    const int idx = r->server - 1;
    const int is_error = strncmp(r->severity, "ERROR", sizeof r->severity) == 0;
    const int is_warn = strncmp(r->severity, "WARN", sizeof r->severity) == 0;
    const int is_login = is_warn &&
        strncmp(r->service, "auth", sizeof r->service) == 0 &&
        strncmp(r->message, "Login failed", sizeof r->message) == 0;
    Alert fired[2];
    int nfired = 0;
    Stats *s = &e->server[idx];

    
    pthread_mutex_lock(&e->lock[idx]);
    s->total++;
    if (is_error) s->errors++;
    if (is_warn) s->warns++;
    if (is_error || is_login) {
        int64_t t = e->clock(e->clock_arg);
        if (is_error && rule_update(&s->rules[0], 5, t))
            fired[nfired++] = (Alert){ r->server, 0, t };
        if (is_login && rule_update(&s->rules[1], 3, t))
            fired[nfired++] = (Alert){ r->server, 1, t };
    }
    pthread_mutex_unlock(&e->lock[idx]);

   
    for (int i = 0; i < nfired; i++) {
        if (e->audit) {
            audit_send(e->audit, &fired[i]);
        } else {
            printf("ALERT server=%d rule=%s time_ns=%lld\n", fired[i].server,
                   fired[i].rule ? "LOGIN" : "ERROR", (long long)fired[i].time_ns);
            fflush(stdout);
        }
    }

}
void engine_destroy(Engine *e){

    if (!e) return;
    for (int i = 0; i < MAX_SERVERS; i++) pthread_mutex_destroy(&e->lock[i]);

}


_Static_assert(sizeof(Alert) <= PIPE_BUF, "Alert must fit in PIPE_BUF");
static int audit_read_loop(int fd) {

    Alert msg;
    size_t have = 0;
    int bad = 0;
    for (;;) {
        ssize_t n = read(fd, (char *)&msg + have, sizeof msg - have);
        if (n < 0) {
            if (errno == EINTR) continue;
            bad = 1; 
            break;
        }
        if (n == 0) break; 
        have += (size_t)n;
        if (have < sizeof msg) continue;
        have = 0;
        if (msg.server < 1 || msg.server > MAX_SERVERS || (msg.rule != 0 && msg.rule != 1)) {
            bad = 1; 
            continue;
        }
        if (printf("ALERT server=%d rule=%s time_ns=%lld\n", msg.server,
                   msg.rule ? "LOGIN" : "ERROR", (long long)msg.time_ns) < 0)
            bad = 1;
    }
    if (have != 0) bad = 1; 
    if (fflush(stdout) != 0) bad = 1;
    return bad;

}
int audit_start(Audit *a) {

    int p[2];
    if (!a) return -1;
    a->fd = -1;
    a->pid = 0;
    atomic_init(&a->failed, 0);
    if (pipe(p) < 0) return -1;
    if (fcntl(p[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(p[1], F_SETFD, FD_CLOEXEC) < 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
   
    struct sigaction ign;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    sigaction(SIGPIPE, &ign, NULL);
   
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    if (pid == 0) {
        close(p[1]);
        
        sigset_t s;
        sigemptyset(&s);
        sigaddset(&s, SIGINT);
        sigaddset(&s, SIGTERM);
        sigprocmask(SIG_BLOCK, &s, NULL);
        int bad = audit_read_loop(p[0]);
        close(p[0]);
        _exit(bad ? 1 : 0);
    }
    close(p[0]);
    a->fd = p[1];
    a->pid = pid;
    return 0;

}
int audit_send(Audit *a, const Alert *event) {

    if (!a || !event) return -1;
    if (a->fd < 0) {
        atomic_store(&a->failed, 1);
        return -1;
    }
    ssize_t n;
    do {
        n = write(a->fd, event, sizeof *event);
    } while (n < 0 && errno == EINTR);
    if (n != (ssize_t)sizeof *event) { 
        atomic_store(&a->failed, 1);
        return -1;
    }
    return 0;

}
int audit_finish(Audit *a) {

    if (!a) return -1;
    int bad = atomic_load(&a->failed) ? 1 : 0;
    if (a->pid > 0) {
        if (a->fd >= 0 && close(a->fd) < 0) bad = 1;
        a->fd = -1; 
        int status = 0;
        pid_t w;
        do {
            w = waitpid(a->pid, &status, 0);
        } while (w < 0 && errno == EINTR);
        if (w != a->pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) bad = 1;
        a->pid = 0;
    }
    return bad ? -1 : 0;

}
void *worker(void *p){

    WorkerArgs *w = p;
    Record r;
    while (queue_pop(w->queue, &r)) {
        if (w->delay_us) sleep_us(w->delay_us); 
        engine_process(w->engine, &r);
    }
    return NULL;

}
int children_spawn(Children *c,int n,int port,int records,unsigned delay,unsigned seed){

    if (!c) return -1;
    memset(c, 0, sizeof *c);
    if (n < 1 || n > MAX_SERVERS || port < 1 || port > 65535 || records < 0) {
        c->failed = 1;
        return -1;
    }
   
    char sport[16], srec[16], sdelay[16], sseed[16];
    snprintf(sport, sizeof sport, "%d", port);
    snprintf(srec, sizeof srec, "%d", records);
    snprintf(sdelay, sizeof sdelay, "%u", delay);
    snprintf(sseed, sizeof sseed, "%u", seed);
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, SIGINT);
    sigaddset(&unblock, SIGTERM);
    for (int i = 0; i < n; i++) {
        char sid[16];
        snprintf(sid, sizeof sid, "%d", i + 1);
        char *argv[] = { "./bin/loggen", sport, sid, srec, sdelay, sseed, NULL };
        pid_t pid = fork();
        if (pid < 0) {
            c->failed = 1; 
            return -1;
        }
        if (pid == 0) {
            sigprocmask(SIG_UNBLOCK, &unblock, NULL); 
            execv(argv[0], argv);
            _exit(127);
        }
        c->pid[i] = pid;
        c->n = i + 1;
    }
    return 0;

}
void children_poll(Children *c){

    for (int i = 0; i < c->n; i++) {
        if (c->pid[i] <= 0) continue;
        int status;
        pid_t w = waitpid(c->pid[i], &status, WNOHANG);
        if (w == 0) continue; 
        if (w < 0 && errno == EINTR) continue;
        if (w < 0) { 
            c->failed = 1;
        } else {
            int ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
           
            if (!ok && WIFSIGNALED(status) && (WTERMSIG(status) == SIGTERM || WTERMSIG(status) == SIGINT)) ok = 1;
            if (!ok) c->failed = 1;
        }
        c->pid[i] = 0;
    }

}
void children_stop(Children *c){

    for (int i = 0; i < c->n; i++)
        if (c->pid[i] > 0) kill(c->pid[i], SIGTERM); 

}
void children_join(Children *c){

    for (int i = 0; i < c->n; i++) {
        if (c->pid[i] <= 0) continue;
        int status = 0;
        pid_t w;
        do {
            w = waitpid(c->pid[i], &status, 0);
        } while (w < 0 && errno == EINTR);
        if (w < 0) {
            c->failed = 1;
        } else {
            int ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
            if (!ok && WIFSIGNALED(status) && (WTERMSIG(status) == SIGTERM || WTERMSIG(status) == SIGINT)) ok = 1;
            if (!ok) c->failed = 1;
        }
        c->pid[i] = 0;
    }

}

static int on_record(void *p,const Record *r){return queue_push(p,r);}
int run_project(int n,int workers,size_t capacity,int records,unsigned delay,unsigned seed,unsigned work_us){

    const int64_t t_start = monotonic_ns(NULL);
    Queue q;
    Engine e;
    Audit audit;
    Children kids;
    WorkerArgs wargs;
    pthread_t tids[64];
    Input *in = NULL;
    int port = 0, nworkers = 0;
    int have_queue = 0, have_engine = 0, have_audit = 0, input_started = 0;
    int interrupted = 0, failed = 0;
    sigset_t sigs, old_mask;

    if (n < 1 || n > MAX_SERVERS || workers < 1 || workers > 64 || capacity == 0) {
        fprintf(stderr, "run_project: invalid arguments\n");
        return 2;
    }
    memset(&kids, 0, sizeof kids);

  
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGINT);
    sigaddset(&sigs, SIGTERM);
    if (pthread_sigmask(SIG_BLOCK, &sigs, &old_mask) != 0) {
        fprintf(stderr, "run_project: cannot block signals\n");
        return 1;
    }

    if (queue_init(&q, capacity) != 0) { fprintf(stderr, "queue_init failed\n"); failed = 1; goto teardown; }
    have_queue = 1;
    if (engine_init(&e, monotonic_ns, NULL) != 0) { fprintf(stderr, "engine_init failed\n"); failed = 1; goto teardown; }
    have_engine = 1;
    
    if (audit_start(&audit) != 0) { fprintf(stderr, "audit_start failed\n"); failed = 1; goto teardown; }
    have_audit = 1;
    e.audit = &audit;
    if (!(in = input_open(n, &port))) { fprintf(stderr, "input_open failed\n"); failed = 1; goto teardown; }
   
    if (children_spawn(&kids, n, port, records, delay, seed) != 0) {
        fprintf(stderr, "children_spawn failed\n");
        failed = 1;
        goto teardown;
    }
    wargs.queue = &q;
    wargs.engine = &e;
    wargs.delay_us = work_us;
    for (; nworkers < workers; nworkers++) {
        if (pthread_create(&tids[nworkers], NULL, worker, &wargs) != 0) {
            fprintf(stderr, "cannot create worker thread\n");
            failed = 1;
            goto teardown;
        }
    }
    if (input_start(in, on_record, &q) != 0) { fprintf(stderr, "input_start failed\n"); failed = 1; goto teardown; }
    input_started = 1;
    fprintf(stderr, "READY\n");

    for (;;) {
        if (input_done(in)) break;
        if (input_failed(in) || atomic_load(&audit.failed)) { failed = 1; break; }
        children_poll(&kids);
        if (kids.failed) { failed = 1; break; }
        struct timespec ts = { 0, 500000 };
        int sig = sigtimedwait(&sigs, NULL, &ts);
        if (sig == SIGINT || sig == SIGTERM) { interrupted = 1; break; }
        if (sig < 0 && errno != EAGAIN && errno != EINTR) { failed = 1; break; }
    }
    if (!interrupted && !failed && input_failed(in)) failed = 1; 

teardown:
   
    if (interrupted || failed) {
        children_stop(&kids);
        if (in) stop_input(in);
    }
   
    if (in && input_started) join_input(in);
    
    if (have_queue) queue_close(&q);
    for (int i = 0; i < nworkers; i++) pthread_join(tids[i], NULL);
    children_join(&kids);
    if (kids.failed) failed = 1;
    if (have_audit && audit_finish(&audit) != 0) failed = 1;
    if (have_queue && have_engine) {
        if (!interrupted && !failed) { 
            uint64_t total = 0;
            for (int i = 0; i < MAX_SERVERS; i++) total += e.server[i].total;
            if (total != (uint64_t)n * (uint64_t)records || total != q.accepted) failed = 1;
        }
       
        struct rusage ru;
        memset(&ru, 0, sizeof ru);
        getrusage(RUSAGE_SELF, &ru);
        double cpu = (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec / 1e6 +
                     (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec / 1e6;
        double sec = (double)(monotonic_ns(NULL) - t_start) / (double)NS;
        print_summary(&q, &e, interrupted, failed, sec, cpu, ru.ru_maxrss);
    }
    if (in) input_free(in);
    if (have_engine) engine_destroy(&e);
    if (have_queue) queue_destroy(&q);
   
    {
        struct timespec zero = { 0, 0 };
        while (sigtimedwait(&sigs, NULL, &zero) > 0) {}
    }
    pthread_sigmask(SIG_SETMASK, &old_mask, NULL);
    return failed ? 1 : 0;
}
