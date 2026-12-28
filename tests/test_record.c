/* test_record.c - checks the recording decisions against a mocked session.
 *
 * The recorder itself needs Windows, but the decision that ends a recording does
 * not: it takes a clock reading and a handful of counters. So a made-up session
 * can drive it here, on any machine, and prove that a recording stops when it
 * was asked to and that both numbers are printed.
 *
 * The case that matters most is the one that shipped: a 320 MB file, 4 MB of
 * data, a 256 MB cap. Twice that stopped a recording at 4.5 s. Here it must run
 * to the full duration.
 */
#include "../src/costtrace.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

static int failures;

#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

#define MB (1024.0 * 1024.0)

/* Run a mocked session at 0.2 s per tick and print exactly what the recorder
 * prints. Returns the elapsed time when it stopped. */
static double mock_run(const char *label, int seconds, unsigned cap_mb,
                       double data_mb_per_s, double file_mb, int have_data,
                       double signal_at, double watchdog_at, ct_stop *why)
{
    int i;
    double t = 0.0;
    ct_stop_state s;
    ct_buf b;

    for (i = 0; i <= 20000; i++) {
        t = (double)i * 0.2;
        memset(&s, 0, sizeof(s));
        s.seconds = seconds;
        s.cap_mb = cap_mb;
        s.buffer_size = 64 * 1024;
        s.have_data = have_data;
        s.data_bytes = have_data ? (uint64_t)(data_mb_per_s * t * MB) : 0;
        s.file_bytes = (uint64_t)(file_mb * MB);
        s.signalled = (signal_at > 0 && t + 1e-9 >= signal_at);
        s.watchdog = (watchdog_at > 0 && t + 1e-9 >= watchdog_at);
        if (ct_stop_decide(t, &s) != CT_GO) break;
    }
    *why = ct_stop_decide(t, &s);

    printf("== %s\n", label);
    printf("stopped after %.1f s: idle.etl\n", t);
    ct_buf_init(&b);
    ct_stop_lines(&b, t, &s);
    if (b.p) fputs(b.p, stdout);
    ct_buf_free(&b);
    printf("\n");
    return t;
}

static void check_stop(const char *what, int seconds, unsigned cap_mb,
                       double data_mb_per_s, double file_mb, int have_data,
                       double signal_at, double watchdog_at,
                       ct_stop expect_why, double expect_secs)
{
    ct_stop why = CT_GO;
    double t = mock_run(what, seconds, cap_mb, data_mb_per_s, file_mb, have_data,
                        signal_at, watchdog_at, &why);
    CHECK(why == expect_why, "%s: stopped for reason %d, expected %d", what, (int)why, (int)expect_why);
    CHECK(fabs(t - expect_secs) < 0.25, "%s: stopped at %.2f s, expected %.2f s", what, t, expect_secs);
}

/* A result with the class counts filled in, rendered the way the report does. */
static void class_table(void)
{
    ct_result r;
    ct_class in[4];
    ct_proc *pr;
    ct_buf b;

    memset(&r, 0, sizeof(r));
    memset(in, 0, sizeof(in));

    snprintf(in[0].name, sizeof(in[0].name), "Thread");
    in[0].type = 36; in[0].count = 10966; in[0].bytes = 1042560;
    snprintf(in[1].name, sizeof(in[1].name), "Image");
    in[1].type = 10; in[1].count = 11574; in[1].bytes = 3140480;
    snprintf(in[2].name, sizeof(in[2].name), "PerfInfo");
    in[2].type = 68; in[2].count = 6418; in[2].bytes = 513440;
    snprintf(in[3].name, sizeof(in[3].name), "Process");
    in[3].type = 1; in[3].count = 218; in[3].bytes = 61040;

    ct_classes_set(&r, in, 4);
    CHECK(r.nclasses == 4, "four classes kept, got %zu", r.nclasses);
    CHECK(strcmp(r.classes[0].name, "Image") == 0, "biggest by bytes first, got %s", r.classes[0].name);
    CHECK(r.classes[3].type == 1, "smallest last, got type %d", r.classes[3].type);
    CHECK(r.event_bytes == 1042560 + 3140480 + 513440 + 61040,
          "total bytes is the sum, got %llu", (unsigned long long)r.event_bytes);

    r.ncpu = 4;
    r.freq = 10000000LL;
    r.session_sec = 4.5;
    r.covered_sec = 4.5;
    r.t_first = 0;
    r.t_last = 45000000;
    r.have_cswitch = 1;
    r.idle_cpu = 42000000;
    r.total_cpu = 45000000;
    r.file_bytes = 320ull * 1024 * 1024;

    pr = (ct_proc *)calloc(2, sizeof(ct_proc));
    if (!pr) { CHECK(0, "out of memory"); return; }
    snprintf(pr[0].name, sizeof(pr[0].name), "System");
    pr[0].pid = 4; pr[0].cpu = 2000000; pr[0].switches = 1200; pr[0].is_idle = 0;
    snprintf(pr[1].name, sizeof(pr[1].name), "firefox.exe");
    pr[1].pid = 3312; pr[1].cpu = 1000000; pr[1].switches = 400; pr[1].is_idle = 0;
    r.procs = pr;
    r.nprocs = 2;

    ct_buf_init(&b);
    ct_report_text(&r, "idle", 0, &b);
    printf("== report tail with class counts\n");
    if (b.p) {
        char *p = strstr(b.p, "What the events weigh");
        if (p) fputs(p, stdout);
        else { CHECK(0, "the report has no class table"); fputs(b.p, stdout); }
    }
    ct_buf_free(&b);
    printf("\n");

    CHECK(r.event_bytes * 2 < r.file_bytes, "the mock file is larger than its events");

    /* An empty class list must leave the section out entirely, not print zeros. */
    {
        ct_result e;
        ct_buf eb;
        memset(&e, 0, sizeof(e));
        ct_classes_set(&e, NULL, 0);
        ct_buf_init(&eb);
        ct_report_text(&e, "idle", 0, &eb);
        CHECK(!eb.p || !strstr(eb.p, "What the events weigh"), "no class counts, no class table");
        ct_buf_free(&eb);
    }

    ct_result_free(&r);   /* frees procs and classes */
}

int main(void)
{
    printf("mocked sessions\n\n");

    /* The shipped failure: a 320 MB file, small data, a 256 MB cap. The file
     * size must not stop anything; the clock must. */
    check_stop("320 MB file, 1 MB/s of data, asked for 10 s", 10, 256, 1.0, 320.0, 1,
               0, 0, CT_STOP_TIME, 10.0);

    /* Same file, a 60 s recording, the volume a real idle minute has. */
    check_stop("320 MB file, 0.4 MB/s of data, asked for 60 s", 60, 256, 0.4, 320.0, 1,
               0, 0, CT_STOP_TIME, 60.0);

    /* No counters at all: still no stop from the file size. */
    check_stop("counters unreadable, 320 MB file, asked for 10 s", 10, 256, 0.0, 320.0, 0,
               0, 0, CT_STOP_TIME, 10.0);

    /* Data really does reach the cap: that stops it, and early. */
    check_stop("data reaches the 256 MB cap in about 2.6 s", 10, 256, 100.0, 320.0, 1,
               0, 0, CT_STOP_CAP, 2.6);

    /* What Windows actually reports for the kernel logger: a buffer count but no
     * buffer size, so no byte figure. The clock must still decide, and the line
     * must say the number is unavailable instead of printing zero. */
    {
        ct_stop_state s;
        ct_buf b;
        memset(&s, 0, sizeof(s));
        s.seconds = 10; s.cap_mb = 256;
        s.buffers_written = 19;
        s.file_bytes = (uint64_t)(368.0 * MB);
        CHECK(ct_stop_decide(10.6, &s) == CT_STOP_TIME, "the clock decides when the byte count is unknown");
        CHECK(ct_stop_decide(4.5, &s) == CT_GO, "4.5 s of a 10 s recording must not stop");
        s.span_s = 8.4;   /* what the 0.1.7 runner run actually produced */
        printf("== the real Windows session: 19 buffers, no buffer size reported\n");
        printf("stopped after 10.3 s: traces\\idle.etl\n");
        ct_buf_init(&b);
        ct_stop_lines(&b, 10.3, &s);
        if (b.p) fputs(b.p, stdout);
        CHECK(b.p && strstr(b.p, "the gap is unexplained"),
              "a trace whose last event is early must say so");
        /* When the session itself died, say that instead of calling it a gap. */
        s.was_running = 0;
        s.span_s = 5.0;
        ct_buf_init(&b);
        ct_stop_lines(&b, 10.3, &s);
        CHECK(b.p && strstr(b.p, "the session ended there and wrote nothing more"),
              "a session that died must be reported as ended, not quiet");
        ct_buf_free(&b);
        ct_buf_free(&b);
        printf("\n");
    }

    /* Ctrl+C. */
    check_stop("Ctrl+C at 3 s of a 60 s recording", 60, 256, 0.4, 320.0, 1,
               3.0, 0, CT_STOP_SIGNAL, 3.0);

    /* The deadline thread only fires when the normal stop never ran, so it is
     * checked directly: a stuck loop is past the duration and still going. */
    {
        ct_stop_state s;
        ct_buf b;
        memset(&s, 0, sizeof(s));
        s.seconds = 60; s.cap_mb = 256; s.buffer_size = 64 * 1024;
        s.have_data = 1;
        s.data_bytes = (uint64_t)(24.0 * MB);
        s.file_bytes = (uint64_t)(320.0 * MB);
        s.watchdog = 1;
        CHECK(ct_stop_decide(70.0, &s) == CT_STOP_WATCHDOG, "the deadline thread outranks the clock");
        s.watchdog = 0;
        CHECK(ct_stop_decide(70.0, &s) == CT_STOP_TIME, "past the duration with nothing wrong, the clock decides");
        s.signalled = 1;
        CHECK(ct_stop_decide(70.0, &s) == CT_STOP_SIGNAL, "a stop signal outranks the clock");
        printf("== deadline thread on a stuck loop at 70 s of a 60 s recording\n");
        printf("stopped after 70.0 s: idle.etl\n");
        s.signalled = 0;
        s.watchdog = 1;
        ct_buf_init(&b);
        ct_stop_lines(&b, 70.0, &s);
        if (b.p) fputs(b.p, stdout);
        ct_buf_free(&b);
        printf("\n");
    }

    /* The buffer size unit. EVENT_TRACE_PROPERTIES.BufferSize is kilobytes; this
     * program works in bytes everywhere else. Asking for 64 * 1024 there asked
     * for 64 MB per buffer, which is what filled every trace file with padding. */
    {
        CHECK(ct_buffer_bytes(64) == 64u * 1024u, "64 KB is 65536 bytes, got %u", ct_buffer_bytes(64));
        CHECK(ct_buffer_bytes(1) == 1024u, "1 KB is 1024 bytes");
        CHECK(ct_buffer_bytes(16384) == 16u * 1024u * 1024u, "16 MB is 16777216 bytes");
        CHECK(ct_buffer_bytes(0) == 0u, "no size, no bytes");
        CHECK(ct_buffer_bytes(0xFFFFFFFFu) == 0xFFFFFFFFu, "an absurd value saturates instead of wrapping");
        printf("== buffer size units\n");
        printf("  64 KB -> %u bytes, 16 MB -> %u bytes\n\n", ct_buffer_bytes(64), ct_buffer_bytes(16384));
    }

    class_table();

    if (failures) { printf("\n%d check(s) failed\n", failures); return 1; }
    printf("all recording checks passed\n");
    return 0;
}
