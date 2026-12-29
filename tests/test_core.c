/* test_core.c - checks the attribution arithmetic on a synthetic trace.
 *
 * Built and run on any machine, no Windows involved: the engine takes plain
 * events, so a made-up timeline with a known answer proves the maths. This is
 * the part that decides whether the numbers in the table are right.
 */
#include "../src/costtrace.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures;

#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static const int64_t FREQ = 10000000LL;   /* QPC: 100 ns ticks */

static int64_t ms(double v) { return (int64_t)(v * (double)FREQ / 1000.0); }

static ct_event ev_switch(int64_t ts, unsigned cpu, unsigned old_tid, unsigned new_tid, unsigned pid)
{
    ct_event e;
    memset(&e, 0, sizeof(e));
    e.kind = CT_EV_CSWITCH;
    e.ts = ts;
    e.cpu = cpu;
    e.old_tid = old_tid;
    e.new_tid = new_tid;
    e.tid = new_tid;
    e.pid = pid;
    return e;
}

static ct_event ev_thread(int64_t ts, unsigned tid, unsigned pid)
{
    ct_event e;
    memset(&e, 0, sizeof(e));
    e.kind = CT_EV_THREAD_START;
    e.ts = ts;
    e.tid = tid;
    e.pid = pid;
    return e;
}

static ct_event ev_process(int64_t ts, unsigned pid, const char *name)
{
    ct_event e;
    memset(&e, 0, sizeof(e));
    e.kind = CT_EV_PROCESS_START;
    e.ts = ts;
    e.pid = pid;
    e.name = name;
    return e;
}

/* Two processes share one processor with the idle thread:
 *   0-300 ms  a.exe (tid 10) on cpu 0
 *   300-500  b.exe (tid 20) on cpu 0
 *   500-2000 idle
 * Total 2000 ms wall on 1 cpu, so the accounting check must read 100%. */
static void test_two_processes(void)
{
    ct_engine *e = ct_engine_new(1, FREQ);
    ct_result r;
    ct_event ev;

    ct_engine_feed(e, &(ct_event){.kind = CT_EV_PROCESS_START, .ts = ms(0), .pid = 100, .name = "a.exe"});
    ct_engine_feed(e, &(ct_event){.kind = CT_EV_PROCESS_START, .ts = ms(0), .pid = 200, .name = "b.exe"});
    ev = ev_thread(ms(0), 10, 100); ct_engine_feed(e, &ev);
    ev = ev_thread(ms(0), 20, 200); ct_engine_feed(e, &ev);

    ev = ev_switch(ms(0), 0, 0, 10, 100); ct_engine_feed(e, &ev);      /* idle -> a */
    ev = ev_switch(ms(300), 0, 10, 20, 200); ct_engine_feed(e, &ev);   /* a -> b */
    ev = ev_switch(ms(500), 0, 20, 0, 0); ct_engine_feed(e, &ev);      /* b -> idle */
    ev = ev_switch(ms(2000), 0, 0, 0, 0); ct_engine_feed(e, &ev);      /* stays idle */

    ct_engine_finish(e, &r);
    CHECK(r.nprocs == 2, "expected 2 processes, got %d", (int)r.nprocs);
    CHECK(ct_ms(r.procs[0].cpu, FREQ) > 299.0 && ct_ms(r.procs[0].cpu, FREQ) < 301.0,
          "a.exe cpu %.1f ms, expected 300", ct_ms(r.procs[0].cpu, FREQ));
    CHECK(ct_ms(r.procs[1].cpu, FREQ) > 199.0 && ct_ms(r.procs[1].cpu, FREQ) < 201.0,
          "b.exe cpu %.1f ms, expected 200", ct_ms(r.procs[1].cpu, FREQ));
    CHECK(ct_ms(r.idle_cpu, FREQ) > 1499.0 && ct_ms(r.idle_cpu, FREQ) < 1501.0,
          "idle %.1f ms, expected 1500", ct_ms(r.idle_cpu, FREQ));
    CHECK(strcmp(r.procs[0].name, "a.exe") == 0, "name a.exe, got %s", r.procs[0].name);
    {
        double avail = ct_wall_ms(&r) * r.ncpu;
        double acc = ct_ms(r.total_cpu, FREQ);
        CHECK(avail > 1999.0 && avail < 2001.0, "wall %.1f, expected 2000", avail);
        CHECK(acc > avail * 0.999 && acc < avail * 1.001, "accounted %.1f of %.1f", acc, avail);
    }
    ct_result_free(&r);
    ct_engine_free(e);
}

/* A thread that was already running when the trace started has no switch-in, so
 * its first span is unknown. It must be counted as unattributed, not guessed. */
static void test_unknown_start(void)
{
    ct_engine *e = ct_engine_new(1, FREQ);
    ct_result r;
    ct_event ev;

    ev = ev_switch(ms(100), 0, 99, 10, 100); ct_engine_feed(e, &ev);   /* 99 was running before */
    ev = ev_switch(ms(400), 0, 10, 0, 0); ct_engine_feed(e, &ev);
    ct_engine_finish(e, &r);
    CHECK(r.switches_unattributed >= 1, "expected an unattributed switch, got %llu",
          (unsigned long long)r.switches_unattributed);
    CHECK(r.nprocs == 1 && ct_ms(r.procs[0].cpu, FREQ) > 299.0 &&
          ct_ms(r.procs[0].cpu, FREQ) < 301.0,
          "the known span should still be 300 ms, got %.1f",
          r.nprocs ? ct_ms(r.procs[0].cpu, FREQ) : -1);
    ct_result_free(&r);
    ct_engine_free(e);
}

/* A thread that is still running when the trace ends is credited up to the end. */
static void test_running_at_end(void)
{
    ct_engine *e = ct_engine_new(2, FREQ);
    ct_result r;
    ct_event ev;

    ev = ev_switch(ms(0), 0, 0, 10, 100); ct_engine_feed(e, &ev);
    ev = ev_switch(ms(250), 1, 0, 11, 100); ct_engine_feed(e, &ev);
    ev = ev_switch(ms(500), 0, 10, 0, 0); ct_engine_feed(e, &ev);
    ct_engine_finish(e, &r);
    CHECK(r.nprocs == 1, "one process");
    CHECK(ct_ms(r.procs[0].cpu, FREQ) > 749.0 && ct_ms(r.procs[0].cpu, FREQ) < 751.0,
          "both threads credited to the end: %.1f ms, expected 750",
          ct_ms(r.procs[0].cpu, FREQ));
    ct_result_free(&r);
    ct_engine_free(e);
}

/* DPC time is charged to the driver image that contains the routine address. */
static void test_driver_time(void)
{
    ct_engine *e = ct_engine_new(1, FREQ);
    ct_result r;
    ct_event ev;

    memset(&ev, 0, sizeof(ev));
    ev.kind = CT_EV_IMAGE_LOAD; ev.ts = 0; ev.pid = 0; ev.kernel_image = 1;
    ev.addr = 0xFFFFF80000000000ULL; ev.size = 0x100000; ev.name = "ndis.sys";
    ct_engine_feed(e, &ev);
    ev.addr = 0xFFFFF80000200000ULL; ev.name = "tcpip.sys";
    ct_engine_feed(e, &ev);

    memset(&ev, 0, sizeof(ev));
    ev.kind = CT_EV_DPC; ev.ts = ms(50); ev.start_ts = ms(30); ev.addr = 0xFFFFF80000001234ULL;
    ct_engine_feed(e, &ev);
    ev.kind = CT_EV_ISR; ev.ts = ms(60); ev.start_ts = ms(50); ev.addr = 0xFFFFF80000200010ULL;
    ct_engine_feed(e, &ev);
    ev.kind = CT_EV_DPC; ev.ts = ms(70); ev.start_ts = ms(65); ev.addr = 0xDEADBEEFULL;
    ct_engine_feed(e, &ev);

    ct_engine_finish(e, &r);
    CHECK(r.nmods == 2, "two modules, got %d", (int)r.nmods);
    CHECK(ct_ms(r.dpc_total, FREQ) > 24.9 && ct_ms(r.dpc_total, FREQ) < 25.1,
          "dpc total %.1f, expected 25", ct_ms(r.dpc_total, FREQ));
    CHECK(ct_ms(r.isr_total, FREQ) > 9.9 && ct_ms(r.isr_total, FREQ) < 10.1,
          "isr total %.1f, expected 10", ct_ms(r.isr_total, FREQ));
    {
        size_t i;
        int found_ndis = 0;
        for (i = 0; i < r.nmods; i++) {
            if (strcmp(r.mods[i].name, "ndis.sys") == 0) {
                found_ndis = 1;
                CHECK(ct_ms(r.mods[i].dpc, FREQ) > 19.9 && ct_ms(r.mods[i].dpc, FREQ) < 20.1,
                      "ndis dpc %.1f, expected 20", ct_ms(r.mods[i].dpc, FREQ));
            }
        }
        CHECK(found_ndis, "ndis.sys missing from the module table");
    }
    ct_result_free(&r);
    ct_engine_free(e);
}

/* A trace with no kernel image loads (an idle trace) keeps the DPC/ISR routine
 * addresses, and they are resolved later against the live driver list. */
static void test_driver_resolution(void)
{
    ct_engine *e = ct_engine_new(1, FREQ);
    ct_result r;
    ct_event ev;
    ct_module mods[2];

    memset(&ev, 0, sizeof(ev));
    ev.kind = CT_EV_DPC; ev.ts = ms(50); ev.start_ts = ms(30); ev.addr = 0xFFFFF80000001234ULL;
    ct_engine_feed(e, &ev);
    ev.kind = CT_EV_ISR; ev.ts = ms(60); ev.start_ts = ms(50); ev.addr = 0xFFFFF80000200010ULL;
    ct_engine_feed(e, &ev);
    ev.kind = CT_EV_DPC; ev.ts = ms(70); ev.start_ts = ms(65); ev.addr = 0xDEADBEEFULL;
    ct_engine_feed(e, &ev);

    ct_engine_finish(e, &r);
    CHECK(r.nmods == 0, "no module images in an idle trace");
    CHECK(r.naddrs == 3, "3 unresolved routines, got %d", (int)r.naddrs);

    memset(mods, 0, sizeof(mods));
    snprintf(mods[0].name, sizeof(mods[0].name), "ndis.sys");
    mods[0].base = 0xFFFFF80000000000ULL; mods[0].size = 0x100000;
    snprintf(mods[1].name, sizeof(mods[1].name), "tcpip.sys");
    mods[1].base = 0xFFFFF80000200000ULL; mods[1].size = 0x100000;
    ct_resolve_addresses(&r, mods, 2);

    CHECK(r.nmods == 2, "two drivers after resolution, got %d", (int)r.nmods);
    CHECK(r.naddrs == 1, "one routine left unmatched, got %d", (int)r.naddrs);
    {
        size_t i;
        int seen_ndis = 0, seen_tcp = 0;
        for (i = 0; i < r.nmods; i++) {
            if (!strcmp(r.mods[i].name, "ndis.sys")) {
                seen_ndis = 1;
                CHECK(ct_ms(r.mods[i].dpc, FREQ) > 19.9 && ct_ms(r.mods[i].dpc, FREQ) < 20.1,
                      "ndis dpc %.1f, expected 20", ct_ms(r.mods[i].dpc, FREQ));
            }
            if (!strcmp(r.mods[i].name, "tcpip.sys")) {
                seen_tcp = 1;
                CHECK(ct_ms(r.mods[i].isr, FREQ) > 9.9 && ct_ms(r.mods[i].isr, FREQ) < 10.1,
                      "tcpip isr %.1f, expected 10", ct_ms(r.mods[i].isr, FREQ));
            }
        }
        CHECK(seen_ndis && seen_tcp, "both drivers present");
    }
    ct_result_free(&r);
    ct_engine_free(e);
}

/* The diff pairs processes by name, sums several processes of the same name,
 * and orders rows by the size of the change. */
static void test_diff(void)
{
    ct_engine *e1 = ct_engine_new(1, FREQ), *e2 = ct_engine_new(1, FREQ);
    ct_result a, b;
    ct_buf buf;
    ct_event ev;

    ct_engine_feed(e1, &(ct_event){.kind = CT_EV_PROCESS_START, .pid = 10, .name = "svchost.exe"});
    ct_engine_feed(e1, &(ct_event){.kind = CT_EV_PROCESS_START, .pid = 11, .name = "svchost.exe"});
    ct_engine_feed(e1, &(ct_event){.kind = CT_EV_PROCESS_START, .pid = 12, .name = "explorer.exe"});
    ev = ev_switch(ms(0), 0, 0, 1, 10); ct_engine_feed(e1, &ev);
    ev = ev_switch(ms(400), 0, 1, 2, 11); ct_engine_feed(e1, &ev);
    ev = ev_switch(ms(500), 0, 2, 3, 12); ct_engine_feed(e1, &ev);
    ev = ev_switch(ms(600), 0, 3, 0, 0); ct_engine_feed(e1, &ev);

    ct_engine_feed(e2, &(ct_event){.kind = CT_EV_PROCESS_START, .pid = 20, .name = "svchost.exe"});
    ct_engine_feed(e2, &(ct_event){.kind = CT_EV_PROCESS_START, .pid = 21, .name = "explorer.exe"});
    ev = ev_switch(ms(0), 0, 0, 1, 20); ct_engine_feed(e2, &ev);
    ev = ev_switch(ms(100), 0, 1, 2, 21); ct_engine_feed(e2, &ev);
    ev = ev_switch(ms(200), 0, 2, 0, 0); ct_engine_feed(e2, &ev);

    ct_engine_finish(e1, &a);
    ct_engine_finish(e2, &b);

    ct_buf_init(&buf);
    ct_diff_text(&a, &b, "before", "after", 10, &buf);
    CHECK(buf.p != NULL, "diff produced no text");
    if (buf.p) {
        /* svchost is two processes before (400 + 100) and one after (100):
         * 500 -> 100 ms, a drop of 400; explorer 100 -> 100, no change */
        char *line = strstr(buf.p, "svchost.exe");
        CHECK(line != NULL, "svchost row missing");
        if (line) {
            CHECK(strstr(line, "-400.0") != NULL, "expected a -400.0 delta: %s", line);
        }
        CHECK(strstr(buf.p, "-80.0%") != NULL, "expected svchost to read -80%%");
    }
    ct_buf_free(&buf);
    ct_result_free(&a);
    ct_result_free(&b);
    ct_engine_free(e1);
    ct_engine_free(e2);
}

/* Two recordings of different lengths are not a fair comparison, so the diff
 * has to say so, show what each one covers and what each one accounted for, and
 * give a per-second figure that is comparable whatever the lengths are. */
static void test_diff_lengths(void)
{
    ct_engine *e1 = ct_engine_new(1, FREQ), *e2 = ct_engine_new(1, FREQ);
    ct_result a, b;
    ct_buf buf;
    ct_event ev;

    /* one second: explorer busy the whole time, idle never runs */
    ct_engine_feed(e1, &(ct_event){.kind = CT_EV_PROCESS_START, .pid = 10, .name = "explorer.exe"});
    ev = ev_switch(ms(0), 0, 0, 1, 10); ct_engine_feed(e1, &ev);
    ev = ev_switch(ms(1000), 0, 1, 0, 0); ct_engine_feed(e1, &ev);

    /* two seconds: the same process, twice as much time to spend */
    ct_engine_feed(e2, &(ct_event){.kind = CT_EV_PROCESS_START, .pid = 20, .name = "explorer.exe"});
    ev = ev_switch(ms(0), 0, 0, 1, 20); ct_engine_feed(e2, &ev);
    ev = ev_switch(ms(2000), 0, 1, 0, 0); ct_engine_feed(e2, &ev);

    ct_engine_finish(e1, &a);
    ct_engine_finish(e2, &b);

    ct_buf_init(&buf);
    ct_diff_text(&a, &b, "one.etl", "two.etl", 10, &buf);
    CHECK(buf.p != NULL, "diff produced no text");
    if (buf.p) {
        CHECK(strstr(buf.p, "NOT THE SAME LENGTH") != NULL,
              "a 1 s against 2 s diff did not warn about the lengths");
        CHECK(strstr(buf.p, "covers 1.00 s") != NULL, "the before span is missing from the header");
        CHECK(strstr(buf.p, "covers 2.00 s") != NULL, "the after span is missing from the header");
        CHECK(strstr(buf.p, "accounted 100.0%") != NULL, "the accounting figure is missing from the header");
        CHECK(strstr(buf.p, "BEFORE /s") != NULL, "there is no per-second column");
        /* 1000 ms over 1 s is 1000 ms/s; 2000 ms over 2 s is also 1000 ms/s, so
         * the per-second figures match even though the millisecond columns do not */
        CHECK(strstr(buf.p, "1000.0") != NULL, "the per-second figure is missing");
    }
    ct_buf_free(&buf);

    /* equal lengths: no warning */
    ct_buf_init(&buf);
    ct_diff_text(&a, &a, "one.etl", "one-again.etl", 10, &buf);
    if (buf.p) CHECK(strstr(buf.p, "NOT THE SAME LENGTH") == NULL,
                     "two identical spans were reported as different lengths");
    ct_buf_free(&buf);

    /* the CSV carries the same per-second figures */
    ct_buf_init(&buf);
    ct_diff_csv(&a, &b, &buf);
    if (buf.p) {
        CHECK(strstr(buf.p, "before_ms_per_s,after_ms_per_s") != NULL,
              "the CSV has no per-second columns");
        CHECK(strstr(buf.p, "\"explorer.exe\",1000.0,2000.0,1000.0,100.0,1000.0,1000.0") != NULL,
              "the CSV row is wrong: %s", buf.p);
    }
    ct_buf_free(&buf);

    ct_result_free(&a);
    ct_result_free(&b);
    ct_engine_free(e1);
    ct_engine_free(e2);
}

/* A trace can carry a clock that does not match the frequency in its header.
 * The timestamps decide, and the report says so. */
static void test_clock_calibration(void)
{
    ct_engine *e = ct_engine_new(1, 10000000LL);   /* header claims 10 MHz */
    ct_result r;
    ct_event ev;
    int64_t f = 10000000LL;

    /* the events actually run at 2.4 GHz: 2.4e9 ticks is one second */
    ev = ev_switch(0, 0, 0, 1, 100); ct_engine_feed(e, &ev);
    ev = ev_switch(2400000000LL, 0, 1, 0, 0); ct_engine_feed(e, &ev);

    /* the trace's own header says the whole thing lasted about a second */
    CHECK(ct_calibrate_freq(ct_engine_span(e), 1.0, &f) == 1, "should recalibrate");
    CHECK(f > 2300000000LL && f < 2500000000LL, "calibrated to %.0f", (double)f);
    ct_engine_set_freq(e, f);
    ct_engine_finish(e, &r);
    CHECK(ct_ms(r.procs[0].cpu, r.freq) > 999.0 && ct_ms(r.procs[0].cpu, r.freq) < 1001.0,
          "one second of CPU, got %.1f ms", ct_ms(r.procs[0].cpu, r.freq));

    /* and it must leave a sane frequency alone */
    {
        int64_t g = 10000000LL;
        CHECK(ct_calibrate_freq(10000000LL, 1.0, &g) == 0, "10 MHz over one second is fine");
        CHECK(g == 10000000LL, "unchanged");
    }
    ct_result_free(&r);
    ct_engine_free(e);
}

/* An empty or wrong trace must say so instead of printing a table of zeros. */
static void test_no_cswitch(void)
{
    ct_engine *e = ct_engine_new(4, FREQ);
    ct_result r;
    ct_buf buf;
    ct_event ev;

    ev = ev_process(0, 4, "System");
    ct_engine_feed(e, &ev);
    ct_engine_finish(e, &r);
    CHECK(!r.have_cswitch, "should report no context switches");
    ct_buf_init(&buf);
    ct_report_text(&r, "empty", 10, &buf);
    CHECK(buf.p && strstr(buf.p, "NO CONTEXT SWITCH EVENTS"), "warning text missing");
    ct_buf_free(&buf);
    ct_result_free(&r);
    ct_engine_free(e);
}

int main(void)
{
    test_two_processes();
    test_unknown_start();
    test_running_at_end();
    test_driver_time();
    test_driver_resolution();
    test_diff();
    test_diff_lengths();
    test_no_cswitch();
    test_clock_calibration();
    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("all core checks passed\n");
    return 0;
}
