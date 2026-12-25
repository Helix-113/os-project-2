
#include "student.c"
#include <assert.h>

#define CHECK(x) do { if(!(x)){fprintf(stderr,"FAIL %s line %d: %s\n",__func__,__LINE__,#x);return 1;} }while(0)

static Record mk(int id, const char *sev) {
    Record r;
    memset(&r, 0, sizeof r);
    r.server = id;
    snprintf(r.severity, sizeof r.severity, "%s", sev);
    return r;
}


static int test_lane_selection(void) {
    Queue q; Record out;
    CHECK(queue_init(&q, 8) == 0);
    const char *sev[] = { "INFO", "error", "ERROR", "DEBUG", "WARN", "WARNING", "" };
    for (int i = 0; i < 7; i++) { Record r = mk(i + 1, sev[i]); CHECK(queue_push(&q, &r) == 1); }
    CHECK(q.lane_count[1] == 2 && q.lane_count[0] == 5);
    queue_close(&q);
   
    const int want[] = { 3, 5, 1, 2, 4, 6, 7 };
    for (int i = 0; i < 7; i++) { CHECK(queue_pop(&q, &out) == 1); CHECK(out.server == want[i]); }
    CHECK(queue_pop(&q, &out) == 0);
    queue_destroy(&q);
    return 0;
}


static int test_burst_pattern(void) {
    Queue q; Record out;
    CHECK(queue_init(&q, 32) == 0);
    for (int i = 1; i <= 6; i++) { Record r = mk(100 + i, "INFO"); CHECK(queue_push(&q, &r)); }
    for (int i = 1; i <= 9; i++) { Record r = mk(i, "ERROR"); CHECK(queue_push(&q, &r)); }
    queue_close(&q);
    const int want[] = { 1, 2, 3, 101, 4, 5, 6, 102, 7, 8, 9, 103, 104, 105, 106 };
    for (int i = 0; i < 15; i++) { CHECK(queue_pop(&q, &out)); CHECK(out.server == want[i]); }
    CHECK(queue_pop(&q, &out) == 0);
    queue_destroy(&q);
    return 0;
}


static int test_streak_reset(void) {
    Queue q; Record out;
    CHECK(queue_init(&q, 16) == 0);
    Record n1 = mk(50, "INFO"), n2 = mk(51, "INFO");
    CHECK(queue_push(&q, &n1)); CHECK(queue_push(&q, &n2));
    for (int i = 1; i <= 8; i++) { Record r = mk(i, "WARN"); CHECK(queue_push(&q, &r)); }
    const int want[] = { 1, 2, 3, 50, 4, 5, 6, 51, 7, 8 };
    for (int i = 0; i < 10; i++) { CHECK(queue_pop(&q, &out)); CHECK(out.server == want[i]); CHECK(q.high_streak <= HIGH_BURST); }
    queue_destroy(&q);
    return 0;
}


typedef struct { Queue *q; atomic_int pushed; atomic_int started; } PushArg;
static void *push_one(void *p) {
    PushArg *a = p; Record r = mk(9, "INFO");
    atomic_store(&a->started, 1);
    atomic_store(&a->pushed, queue_push(a->q, &r));
    return NULL;
}

static int test_shared_capacity_blocks(void) {
    Queue q;
    Record out;

    CHECK(queue_init(&q, 3) == 0);

    Record h = mk(1, "ERROR");
    Record n = mk(2, "INFO");

    CHECK(queue_push(&q, &h));
    CHECK(queue_push(&q, &n));
    CHECK(queue_push(&q, &h));

    CHECK(q.count == 3 && q.peak == 3);

    PushArg a = { &q, -1, 0 };
    pthread_t t;

    CHECK(pthread_create(&t, NULL, push_one, &a) == 0);

    sleep_us(100000);

    
    CHECK(atomic_load(&a.started) &&
          atomic_load(&a.pushed) == -1);

    
    CHECK(queue_pop(&q, &out) == 1);

    CHECK(pthread_join(t, NULL) == 0);

    CHECK(atomic_load(&a.pushed) == 1);

    CHECK(q.count == 3 &&
          q.peak == 3 &&
          q.accepted == 4);

    queue_close(&q);

    while (queue_pop(&q, &out)) {
        
    }

    queue_destroy(&q);

    return 0;
}

typedef struct { Queue *q; atomic_int result; } PopArg;
static void *pop_one(void *p) { PopArg *a = p; Record r; atomic_store(&a->result, queue_pop(a->q, &r)); return NULL; }
static int test_close_wakes_everyone(void) {
    Queue full, empty;
    CHECK(queue_init(&full, 1) == 0 && queue_init(&empty, 4) == 0);
    Record r = mk(1, "INFO");
    CHECK(queue_push(&full, &r) == 1);
    PushArg pa = { &full, -1, 0 };
    PopArg ca = { &empty, -1 };
    pthread_t tp, tc;
    CHECK(pthread_create(&tp, NULL, push_one, &pa) == 0);
    CHECK(pthread_create(&tc, NULL, pop_one, &ca) == 0);
    sleep_us(100000);
    CHECK(atomic_load(&pa.pushed) == -1 && atomic_load(&ca.result) == -1);
    queue_close(&full); queue_close(&empty);
    pthread_join(tp, NULL); pthread_join(tc, NULL);
    CHECK(atomic_load(&pa.pushed) == 0);         
    CHECK(atomic_load(&ca.result) == 0);
    CHECK(full.accepted == 1 && full.count == 1);  
    Record out;
    CHECK(queue_push(&full, &r) == 0);            
    CHECK(queue_pop(&full, &out) == 1 && out.server == 1);  
    CHECK(queue_pop(&full, &out) == 0);
    queue_destroy(&full); queue_destroy(&empty);
    return 0;
}


static int test_init_destroy(void) {
    Queue q;
    CHECK(queue_init(&q, 0) != 0);
    CHECK(queue_init(&q, SIZE_MAX / 2) != 0);
    CHECK(queue_init(&q, 1) == 0);
    queue_destroy(&q);
    queue_destroy(&q); /* harmless */
    return 0;
}


typedef struct { Queue *q; int n; } Feed;
static void *feeder(void *p) {
    Feed *f = p;
    for (int i = 0; i < f->n; i++) { Record r = mk(i, i % 3 ? "INFO" : "ERROR"); r.server = i; queue_push(f->q, &r); }
    queue_close(f->q);
    return NULL;
}
static int test_capacity_one_handoff(void) {
    Queue q; Record out;
    CHECK(queue_init(&q, 1) == 0);
    Feed f = { &q, 5000 };
    pthread_t t;
    CHECK(pthread_create(&t, NULL, feeder, &f) == 0);
    int got = 0, last_hi = -1, last_lo = -1;
    while (queue_pop(&q, &out)) {
        got++;
        int hi = out.server % 3 == 0;
        if (hi) { CHECK(out.server > last_hi); last_hi = out.server; }
        else    { CHECK(out.server > last_lo); last_lo = out.server; }
    }
    pthread_join(t, NULL);
    CHECK(got == 5000 && q.accepted == 5000 && q.peak == 1);
    queue_destroy(&q);
    return 0;
}


#define NPROD 6
#define NCONS 5
#define PER   20000
typedef struct { Queue *q; int id; } Prod;
static void *prod_main(void *p) {
    Prod *a = p;
    for (int i = 0; i < PER; i++) {
        Record r = mk(a->id, (i & 1) ? "WARN" : "INFO");
        snprintf(r.message, sizeof r.message, "%d", i);
        queue_push(a->q, &r);
    }
    return NULL;
}
typedef struct { Queue *q; unsigned char *seen; long count; pthread_mutex_t *m; } Cons;
static void *cons_main(void *p) {
    Cons *c = p; Record r;
    while (queue_pop(c->q, &r)) {
        int i = atoi(r.message);
        pthread_mutex_lock(c->m);
        c->seen[(size_t)(r.server - 1) * PER + (size_t)i]++;
        pthread_mutex_unlock(c->m);
        c->count++;
    }
    return NULL;
}
static int test_stress_no_loss(void) {
    Queue q;
    CHECK(queue_init(&q, 7) == 0);
    unsigned char *seen = calloc((size_t)NPROD * PER, 1);
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_t tp[NPROD], tc[NCONS];
    Prod prods[NPROD]; Cons cons[NCONS];
    for (int i = 0; i < NCONS; i++) { cons[i] = (Cons){ &q, seen, 0, &m }; pthread_create(&tc[i], NULL, cons_main, &cons[i]); }
    for (int i = 0; i < NPROD; i++) { prods[i] = (Prod){ &q, i + 1 }; pthread_create(&tp[i], NULL, prod_main, &prods[i]); }
    for (int i = 0; i < NPROD; i++) pthread_join(tp[i], NULL);
    queue_close(&q);
    long total = 0;
    for (int i = 0; i < NCONS; i++) { pthread_join(tc[i], NULL); total += cons[i].count; }
    CHECK(total == (long)NPROD * PER);
    for (size_t i = 0; i < (size_t)NPROD * PER; i++) CHECK(seen[i] == 1);
    CHECK(q.accepted == (uint64_t)NPROD * PER && q.peak <= 7 && q.count == 0);
    free(seen);
    queue_destroy(&q);
    return 0;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } tests[] = {
        { "lane selection", test_lane_selection },
        { "burst pattern 3:1", test_burst_pattern },
        { "streak reset", test_streak_reset },
        { "shared capacity blocks", test_shared_capacity_blocks },
        { "close wakes everyone", test_close_wakes_everyone },
        { "init/destroy edge cases", test_init_destroy },
        { "capacity one hand-off", test_capacity_one_handoff },
        { "mpmc stress", test_stress_no_loss },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        int rc = tests[i].fn();
        printf("[%s] queue: %s\n", rc ? "FAIL" : " ok ", tests[i].name);
        bad |= rc;
    }
    return bad;
}
