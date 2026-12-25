
#include "student.c"
#include <assert.h>

#define CHECK(x) do { if(!(x)){fprintf(stderr,"FAIL %s line %d: %s\n",__func__,__LINE__,#x);return 1;} }while(0)
#define SEC(x) ((int64_t)((x) * 1e9 + 0.5))

static int64_t fake_now;
static int64_t fake_clock(void *arg) { (void)arg; return fake_now; }

static Record rec(int server, const char *service, const char *sev, const char *msg) {
    Record r;
    memset(&r, 0, sizeof r);
    r.server = server;
    snprintf(r.service, sizeof r.service, "%s", service);
    snprintf(r.severity, sizeof r.severity, "%s", sev);
    snprintf(r.message, sizeof r.message, "%s", msg);
    return r;
}
static void feed(Engine *e, Record r, int64_t t) { fake_now = t; engine_process(e, &r); }
static Record err(int s) { return rec(s, "db", "ERROR", "x"); }
static Record login(int s) { return rec(s, "auth", "WARN", "Login failed"); }


static int redirect_begin(void) {
    fflush(stdout);
    int saved = dup(1);
    FILE *f = tmpfile();
    dup2(fileno(f), 1);
    fclose(f); 
    return saved;
}
static void redirect_end(int saved, char *buf, size_t cap) {
    fflush(stdout);
    off_t len = lseek(1, 0, SEEK_CUR);
    lseek(1, 0, SEEK_SET);
    ssize_t n = read(1, buf, cap - 1);
    buf[n < 0 ? 0 : n] = 0;
    (void)len;
    dup2(saved, 1);
    close(saved);
}

static int test_threshold_and_format(void) {
    Engine e; char out[512];
    CHECK(engine_init(&e, fake_clock, NULL) == 0);
    int saved = redirect_begin();
    for (int i = 0; i < 4; i++) feed(&e, err(3), SEC(i));
    CHECK(e.server[2].rules[0].alerts == 0);       
    feed(&e, err(3), SEC(4));                    
    redirect_end(saved, out, sizeof out);
    CHECK(e.server[2].rules[0].alerts == 1 && e.server[2].rules[0].suppressed == 0);
    CHECK(strcmp(out, "ALERT server=3 rule=ERROR time_ns=4000000000\n") == 0);
    CHECK(e.server[2].total == 5 && e.server[2].errors == 5 && e.server[2].warns == 0);
    engine_destroy(&e);
    return 0;
}

static int test_window_edge_is_exclusive(void) {
    Engine e; char out[512];
    CHECK(engine_init(&e, fake_clock, NULL) == 0);
    int saved = redirect_begin();
    
    int64_t t[] = { 0, 2, 4, 6, 10 };
    for (int i = 0; i < 5; i++) feed(&e, err(1), SEC(t[i]));
    CHECK(e.server[0].rules[0].alerts == 0);
    feed(&e, err(1), SEC(12));                      
    CHECK(e.server[0].rules[0].alerts == 0);
    feed(&e, err(1), SEC(12) + 500000000);         
    CHECK(e.server[0].rules[0].alerts == 1);
    redirect_end(saved, out, sizeof out);
    engine_destroy(&e);
    return 0;
}

static int test_suppression_and_sixty_second_edge(void) {
    Engine e; char out[1024];
    CHECK(engine_init(&e, fake_clock, NULL) == 0);
    int saved = redirect_begin();
    for (int i = 0; i <= 4; i++) feed(&e, err(2), SEC(i));          
    feed(&e, err(2), SEC(5));                                        
    Rule *r = &e.server[1].rules[0];
    CHECK(r->alerts == 1 && r->suppressed == 1 && r->last_alert == SEC(4));
    
    double b[] = { 59, 59.25, 59.5, 59.75 };
    for (int i = 0; i < 4; i++) feed(&e, err(2), SEC(b[i]));
    feed(&e, err(2), SEC(4) + 59999999999LL);                       
    CHECK(r->alerts == 1 && r->suppressed == 2 && r->last_alert == SEC(4));
    feed(&e, err(2), SEC(64));                                      
    CHECK(r->alerts == 2 && r->last_alert == SEC(64));
    redirect_end(saved, out, sizeof out);
    CHECK(strstr(out, "time_ns=64000000000") != NULL);
    int lines = 0; for (char *p = out; *p; p++) lines += *p == '\n';
    CHECK(lines == 2);                                             
    engine_destroy(&e);
    return 0;
}

static int test_login_rule_matching(void) {
    Engine e; char out[512];
    CHECK(engine_init(&e, fake_clock, NULL) == 0);
    int saved = redirect_begin();
    
    feed(&e, rec(1, "app", "WARN", "Login failed"), SEC(1));
    feed(&e, rec(1, "auth", "ERROR", "Login failed"), SEC(2));
    feed(&e, rec(1, "auth", "WARN", "Login failed!"), SEC(3));
    feed(&e, rec(1, "auth", "WARN", "login failed"), SEC(4));
    feed(&e, rec(1, "auth", "INFO", "Login failed"), SEC(5));
    CHECK(e.server[0].rules[1].count == 0 && e.server[0].rules[1].alerts == 0);
    CHECK(e.server[0].rules[0].count == 1);        
    feed(&e, login(1), SEC(10)); feed(&e, login(1), SEC(11));
    CHECK(e.server[0].rules[1].alerts == 0);
    feed(&e, login(1), SEC(12));                      
    CHECK(e.server[0].rules[1].alerts == 1);
    redirect_end(saved, out, sizeof out);
    CHECK(strcmp(out, "ALERT server=1 rule=LOGIN time_ns=12000000000\n") == 0);
    CHECK(e.server[0].warns == 6 && e.server[0].errors == 1 && e.server[0].total == 8);
    engine_destroy(&e);
    return 0;
}

static int test_independent_servers_and_rules(void) {
    Engine e; char out[2048];
    CHECK(engine_init(&e, fake_clock, NULL) == 0);
    int saved = redirect_begin();
   
    for (int i = 0; i < 4; i++) { feed(&e, err(1), SEC(i)); feed(&e, err(2), SEC(i) + 1); }
    CHECK(e.server[0].rules[0].alerts == 0 && e.server[1].rules[0].alerts == 0);
    feed(&e, err(2), SEC(4));
    CHECK(e.server[0].rules[0].alerts == 0 && e.server[1].rules[0].alerts == 1);
    feed(&e, err(1), SEC(4) + 2);
    CHECK(e.server[0].rules[0].alerts == 1);         
   
    feed(&e, login(1), SEC(5)); feed(&e, login(1), SEC(5) + 1); feed(&e, login(1), SEC(5) + 2);
    CHECK(e.server[0].rules[1].alerts == 1 && e.server[0].rules[0].alerts == 1);
    redirect_end(saved, out, sizeof out);
    engine_destroy(&e);
    return 0;
}

static int test_ignores_bad_server_id(void) {
    Engine e;
    CHECK(engine_init(&e, fake_clock, NULL) == 0);
    Record r = err(0); fake_now = 1; engine_process(&e, &r);
    r = err(11); engine_process(&e, &r);
    r = err(-4); engine_process(&e, &r);
    for (int i = 0; i < MAX_SERVERS; i++) CHECK(e.server[i].total == 0);
    engine_destroy(&e);
    return 0;
}

static int test_null_clock_uses_monotonic(void) {
    Engine e;
    CHECK(engine_init(&e, NULL, NULL) == 0);
    CHECK(e.clock == monotonic_ns);
    int64_t a = e.clock(e.clock_arg), b = e.clock(e.clock_arg);
    CHECK(b >= a && a > 0);
    engine_destroy(&e);
    return 0;
}


#define NT 8
#define EACH 25000
typedef struct { Engine *e; int seed; } Load;
static void *load_main(void *p) {
    Load *l = p;
    unsigned s = (unsigned)l->seed * 2654435761u + 1;
    for (int i = 0; i < EACH; i++) {
        s = s * 1664525u + 1013904223u;
        int server = 1 + (int)((s >> 8) % 10);
        unsigned k = (s >> 20) % 10;
        Record r = rec(server, k < 2 ? "auth" : "db", k < 4 ? "ERROR" : k < 7 ? "WARN" : "INFO", k < 2 ? "Login failed" : "x");
        engine_process(l->e, &r);
    }
    return NULL;
}
static int test_concurrent_counters(void) {
    Engine e;
    CHECK(engine_init(&e, NULL, NULL) == 0);
    int saved = redirect_begin();
    pthread_t t[NT]; Load l[NT];
    for (int i = 0; i < NT; i++) { l[i] = (Load){ &e, i + 1 }; pthread_create(&t[i], NULL, load_main, &l[i]); }
    for (int i = 0; i < NT; i++) pthread_join(t[i], NULL);
    char sink[65536];
    redirect_end(saved, sink, sizeof sink);
    uint64_t total = 0, errors = 0, warns = 0;
    for (int i = 0; i < MAX_SERVERS; i++) { total += e.server[i].total; errors += e.server[i].errors; warns += e.server[i].warns; }
    CHECK(total == (uint64_t)NT * EACH);
    
    uint64_t te = 0, tw = 0;
    for (int th = 1; th <= NT; th++) {
        unsigned s = (unsigned)th * 2654435761u + 1;
        for (int i = 0; i < EACH; i++) { s = s * 1664525u + 1013904223u; unsigned k = (s >> 20) % 10; te += k < 4; tw += k >= 4 && k < 7; }
    }
    CHECK(errors == te && warns == tw);
    engine_destroy(&e);
    return 0;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } tests[] = {
        { "5 errors in 10 s raise one alert, exact output line", test_threshold_and_format },
        { "record exactly 10 s old is outside the window", test_window_edge_is_exclusive },
        { "60 s suppression, boundary at exactly 60 s", test_suppression_and_sixty_second_edge },
        { "login rule needs auth + WARN + exact message", test_login_rule_matching },
        { "servers and rules are independent", test_independent_servers_and_rules },
        { "invalid server id is ignored", test_ignores_bad_server_id },
        { "NULL clock falls back to monotonic_ns", test_null_clock_uses_monotonic },
        { "8 threads, exact counters", test_concurrent_counters },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        int rc = tests[i].fn();
        fprintf(stderr, "[%s] engine: %s\n", rc ? "FAIL" : " ok ", tests[i].name);
        bad |= rc;
    }
    return bad;
}
