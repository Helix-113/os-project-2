
#include "student.c"

#define CHECK(x) do { if(!(x)){fprintf(stderr,"FAIL %s line %d: %s\n",__func__,__LINE__,#x);return 1;} }while(0)

static int saved_fd = -1, cap_fd = -1;
static void cap_begin(void) {
    fflush(stdout);
    saved_fd = dup(1);
    FILE *f = tmpfile();
    cap_fd = dup(fileno(f));
    fclose(f);
    dup2(cap_fd, 1);
}

static size_t cap_end(char *buf, size_t cap) {
    fflush(stdout);
    dup2(saved_fd, 1);
    close(saved_fd);
    lseek(cap_fd, 0, SEEK_SET);
    ssize_t n = read(cap_fd, buf, cap - 1);
    if (n < 0) n = 0;
    buf[n] = 0;
    close(cap_fd);
    return (size_t)n;
}
static int count_lines(const char *s) { int n = 0; for (; *s; s++) n += *s == '\n'; return n; }


typedef struct { int fd; const unsigned char *data; size_t len, chunk; } Dribble;
static void *dribble_main(void *p) {
    Dribble *d = p;
    for (size_t off = 0; off < d->len; off += d->chunk) {
        size_t n = d->len - off < d->chunk ? d->len - off : d->chunk;
        if (write(d->fd, d->data + off, n) != (ssize_t)n) break;
        sleep_us(200);
    }
    close(d->fd);
    return NULL;
}
static int run_reader(const Alert *msgs, size_t count, size_t extra_bytes, size_t chunk, char *out, size_t cap, int *rc) {
    int p[2];
    CHECK(pipe(p) == 0);
    unsigned char data[1024];
    if (count) memcpy(data, msgs, count * sizeof *msgs);
    size_t len = count * sizeof *msgs;
    for (size_t i = 0; i < extra_bytes; i++) data[len++] = 0xAB;
    Dribble d = { p[1], data, len, chunk };
    pthread_t t;
    cap_begin();
    CHECK(pthread_create(&t, NULL, dribble_main, &d) == 0);
    *rc = audit_read_loop(p[0]);
    pthread_join(t, NULL);
    cap_end(out, cap);
    close(p[0]);
    return 0;
}

static int test_reader_short_reads(void) {
    Alert m[3] = { { 1, 0, 1000000000LL }, { 10, 1, 25000000000LL }, { 7, 0, 3 } };
    char out[512]; int rc = -1;
    CHECK(run_reader(m, 3, 0, 5, out, sizeof out, &rc) == 0);       
    CHECK(rc == 0);
    CHECK(strcmp(out, "ALERT server=1 rule=ERROR time_ns=1000000000\n"
                      "ALERT server=10 rule=LOGIN time_ns=25000000000\n"
                      "ALERT server=7 rule=ERROR time_ns=3\n") == 0);
    return 0;
}
static int test_reader_eof_mid_message_fails(void) {
    Alert m[1] = { { 2, 1, 42 } };
    char out[256]; int rc = 0;
    CHECK(run_reader(m, 1, 7, 16, out, sizeof out, &rc) == 0);
    CHECK(rc != 0);                                                   
    CHECK(count_lines(out) == 1);                                    
    return 0;
}
static int test_reader_rejects_invalid_but_keeps_draining(void) {
    Alert m[4] = { { 0, 0, 1 }, { 11, 0, 2 }, { 3, 2, 3 }, { 4, 1, 4 } };
    char out[256]; int rc = 0;
    CHECK(run_reader(m, 4, 0, 16, out, sizeof out, &rc) == 0);
    CHECK(rc != 0);
    CHECK(strcmp(out, "ALERT server=4 rule=LOGIN time_ns=4\n") == 0);
    return 0;
}
static int test_reader_empty_pipe_is_success(void) {
    char out[64]; int rc = 5;
    CHECK(run_reader(NULL, 0, 0, 1, out, sizeof out, &rc) == 0);
    CHECK(rc == 0 && out[0] == 0);
    return 0;
}


typedef struct { Audit *a; int server; int n; int bad; } Sender;
static void *sender_main(void *p) {
    Sender *s = p;
    for (int i = 0; i < s->n; i++) {
        Alert a = { s->server, i & 1, (int64_t)i * 1000 + s->server };
        if (audit_send(s->a, &a) != 0) s->bad++;
    }
    return NULL;
}
static int test_roundtrip_concurrent_writers(void) {
    Audit a; char *out = malloc(1 << 20);
    cap_begin();
    CHECK(audit_start(&a) == 0);
    CHECK(a.pid > 0 && a.fd >= 0);
    CHECK((fcntl(a.fd, F_GETFD) & FD_CLOEXEC) != 0);                 
    pthread_t t[6]; Sender s[6];
    for (int i = 0; i < 6; i++) { s[i] = (Sender){ &a, i + 1, 3000, 0 }; pthread_create(&t[i], NULL, sender_main, &s[i]); }
    for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);
    int rc = audit_finish(&a);
    cap_end(out, 1 << 20);
    CHECK(rc == 0);
    CHECK(count_lines(out) == 6 * 3000);
   
    static unsigned char seen[7][3000];
    memset(seen, 0, sizeof seen);
    char *line = out;
    for (int i = 0; i < 6 * 3000; i++) {
        int srv, k; long long t_ns; char rule[8];
        CHECK(sscanf(line, "ALERT server=%d rule=%7s time_ns=%lld", &srv, rule, &t_ns) == 3);
        k = (int)((t_ns - srv) / 1000);
        CHECK(srv >= 1 && srv <= 6 && k >= 0 && k < 3000);
        CHECK(strcmp(rule, (k & 1) ? "LOGIN" : "ERROR") == 0);
        CHECK(++seen[srv][k] == 1);
        line = strchr(line, '\n') + 1;
    }
    free(out);
    CHECK(a.pid == 0 && a.fd == -1);
    CHECK(waitpid(-1, NULL, WNOHANG) < 0 && errno == ECHILD);       
    return 0;
}

static int test_dead_reader_is_reported_not_fatal(void) {
    Audit a; char out[256];
    cap_begin();
    CHECK(audit_start(&a) == 0);
    Alert x = { 1, 0, 1 };
    CHECK(audit_send(&a, &x) == 0);
    kill(a.pid, SIGKILL);
    int w = 0;
    for (int i = 0; i < 200 && w == 0; i++) {                      
        sleep_us(5000);
        if (audit_send(&a, &x) != 0) w = 1;
    }
    CHECK(w == 1);                                                    
    CHECK(atomic_load(&a.failed) == 1);
    CHECK(audit_finish(&a) != 0);
    cap_end(out, sizeof out);
    return 0;
}

static int test_finish_without_traffic(void) {
    Audit a; char out[64];
    cap_begin();
    CHECK(audit_start(&a) == 0);
    int rc = audit_finish(&a);
    cap_end(out, sizeof out);
    CHECK(rc == 0 && out[0] == 0);
    CHECK(audit_finish(&a) == 0);                                    
    return 0;
}

static int test_engine_through_audit(void) {
    
    Engine e; Audit a; char out[256];
    cap_begin();
    CHECK(audit_start(&a) == 0);
    CHECK(engine_init(&e, NULL, NULL) == 0);
    e.audit = &a;
    Record r; memset(&r, 0, sizeof r);
    r.server = 5; strcpy(r.service, "auth"); strcpy(r.severity, "WARN"); strcpy(r.message, "Login failed");
    for (int i = 0; i < 3; i++) engine_process(&e, &r);
    engine_destroy(&e);
    int rc = audit_finish(&a);
    cap_end(out, sizeof out);
    CHECK(rc == 0);
    CHECK(strncmp(out, "ALERT server=5 rule=LOGIN time_ns=", 34) == 0 && count_lines(out) == 1);
    CHECK(e.server[4].rules[1].alerts == 1);
    return 0;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } tests[] = {
        { "reader assembles messages from 5-byte pieces", test_reader_short_reads },
        { "EOF in the middle of a message is a failure", test_reader_eof_mid_message_fails },
        { "invalid ids are rejected, stream keeps draining", test_reader_rejects_invalid_but_keeps_draining },
        { "EOF on an empty pipe is success", test_reader_empty_pipe_is_success },
        { "6 concurrent writers, no loss, no interleaving", test_roundtrip_concurrent_writers },
        { "killed audit process gives EPIPE, not SIGPIPE", test_dead_reader_is_reported_not_fatal },
        { "start then finish with no alerts", test_finish_without_traffic },
        { "engine -> pipe -> audit child", test_engine_through_audit },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        int rc = tests[i].fn();
        fprintf(stderr, "[%s] audit: %s\n", rc ? "FAIL" : " ok ", tests[i].name);
        bad |= rc;
    }
    return bad;
}
