/* costtrace.h - CostTrace, a Windows boot/idle cost tracer.
 *
 * The analysis engine (core.c) is plain C with no OS dependency so it can be
 * tested anywhere; the Windows layer (etw.c, services.c) feeds it events.
 */
#ifndef COSTTRACE_H
#define COSTTRACE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

#define CT_VERSION_STR "1.0.0"

#define CT_MAX_NAME     64
#define CT_MAX_SERVICES 200

#define CT_DEFAULT_MAX_MB 256u
#define CT_MIN_MAX_MB      8u
#define CT_MAX_MAX_MB   2048u   /* hard ceiling: the cap can never be turned off */

#define CT_PID_UNKNOWN 0xFFFFFFFFu
#define CT_TID_UNKNOWN 0xFFFFFFFFu

enum ct_event_kind {
    CT_EV_CSWITCH = 1,
    CT_EV_THREAD_START,
    CT_EV_THREAD_RUNDOWN,
    CT_EV_PROCESS_START,
    CT_EV_PROCESS_RUNDOWN,
    CT_EV_PROCESS_STOP,
    CT_EV_IMAGE_LOAD,
    CT_EV_DPC,
    CT_EV_ISR
};

/* One decoded event. The Windows layer fills this in; nothing else touches ETW. */
typedef struct {
    int      kind;
    int64_t  ts;        /* event timestamp, QPC ticks */
    int64_t  start_ts;  /* DPC/ISR: when the interrupt/DPC began */
    uint32_t pid;       /* process id from the event, or CT_PID_UNKNOWN */
    uint32_t tid;       /* thread id from the event, or CT_TID_UNKNOWN */
    uint32_t old_tid;   /* CSWITCH: thread that was switched out */
    uint32_t new_tid;   /* CSWITCH: thread that was switched in */
    unsigned cpu;       /* processor the event was logged on */
    uint64_t addr;      /* DPC/ISR routine, or image base */
    uint64_t size;      /* image size */
    const char *name;   /* process image name / module file name (UTF-8), or NULL */
    int      kernel_image;
} ct_event;

typedef struct {
    uint32_t pid;
    char     name[CT_MAX_NAME];
    char     services[CT_MAX_SERVICES];
    int64_t  cpu;              /* ticks of CPU time attributed to this process */
    uint64_t switches;
    uint64_t threads;
    int64_t  first_ts, last_ts;
    int      is_idle;
} ct_proc;

typedef struct {
    char     name[CT_MAX_NAME];
    uint64_t base, size;
    int64_t  dpc, isr;         /* ticks */
    uint64_t dpc_count, isr_count;
    char     service[96];
} ct_module;

/* What one event class contributed, by count and by bytes of payload. */
typedef struct {
    char     name[40];         /* class name, or the provider's own name */
    int      type;             /* event id as it sits in the file */
    uint64_t count;
    uint64_t bytes;
    unsigned char guid[16];    /* the provider GUID, so an unknown class is nameable */
    int      decoded;          /* 1 if this tool reads these events into the report */
} ct_class;

/* One DPC/ISR routine address, before it is known which driver owns it. */
typedef struct {
    uint64_t addr;
    int64_t  dpc, isr;
    uint64_t count;
} ct_addr;

typedef struct {
    int      ncpu;
    int64_t  freq;             /* QPC ticks per second */
    int64_t  t_first, t_last;  /* span of the events we actually saw */

    ct_proc   *procs;
    size_t     nprocs;
    ct_module *mods;
    size_t     nmods;
    ct_addr   *addrs;          /* routines no trace module owned */
    size_t     naddrs;
    ct_class  *classes;        /* every class in the file, by count and bytes */
    size_t     nclasses;
    uint64_t   event_bytes;    /* total payload bytes read from the trace */
    uint64_t   file_bytes;     /* the file on disk */
    int        status;         /* ct_rec_status, for a recording */
    double     requested_sec;  /* the time that was asked for, 0 if unknown */

    uint64_t ev_total, ev_cswitch, ev_dpc, ev_isr, ev_proc, ev_thread, ev_image;
    uint64_t switches_unattributed;
    uint64_t dpc_suspect;      /* DPC/ISR samples with impossible durations */

    int64_t  idle_cpu;
    int64_t  total_cpu;        /* everything, idle included */
    int64_t  dpc_total, isr_total;
    int64_t  freq_stated;      /* what the trace claimed, before calibration */
    int      freq_recalibrated;
    double   session_sec;      /* how long the session ran */
    double   covered_sec;      /* how much of it the events in the file cover */
    int      have_cswitch;
} ct_result;

typedef struct ct_engine ct_engine;

ct_engine *ct_engine_new(int ncpu, int64_t freq);
void       ct_engine_free(ct_engine *e);
void       ct_engine_feed(ct_engine *e, const ct_event *ev);
void       ct_engine_finish(ct_engine *e, ct_result *r);
int64_t    ct_engine_span(const ct_engine *e);
void       ct_engine_set_freq(ct_engine *e, int64_t freq);

/* Timestamps are raw, in whatever unit the recorder's clock used. If the stated
 * frequency and the timestamps disagree about how long the trace lasted, the
 * timestamps win. Returns 1 when the frequency was changed. */
int        ct_calibrate_freq(int64_t span_ticks, double wall_seconds, int64_t *freq);

void ct_result_free(ct_result *r);

/* Merge the per-address DPC/ISR time into modules, using a module list from
 * anywhere (trace image events, or the live driver list). Addresses that match
 * nothing are kept. */
void ct_resolve_addresses(ct_result *r, const ct_module *mods, size_t nmods);

double ct_ms(int64_t ticks, int64_t freq);
double ct_wall_ms(const ct_result *r);

/* Text rendering. Portable: writes into a growable buffer so the CLI can print
 * it and the GUI can show it without duplicating any logic. */
typedef struct {
    char  *p;
    size_t len, cap;
} ct_buf;

void ct_buf_init(ct_buf *b);
void ct_buf_free(ct_buf *b);
void ct_buf_addf(ct_buf *b, const char *fmt, ...);

void ct_report_text(const ct_result *r, const char *title, int topn, ct_buf *out);
void ct_report_csv(const ct_result *r, ct_buf *out);
/* A diff between recordings of different lengths is not a fair comparison, so
 * say so above a tolerance of 2% of the longer one. */
#define CT_DIFF_SPAN_TOLERANCE 0.02
double ct_accounted_pct(const ct_result *r);
int    ct_accounted_ok(double pct);
void ct_diff_text(const ct_result *a, const ct_result *b,
                  const char *label_a, const char *label_b, int topn, ct_buf *out);
void ct_diff_csv(const ct_result *a, const ct_result *b, ct_buf *out);

/* How a recording ended. A recording shorter than the time asked for must never
 * look like a success, so this travels with the result into every output. */
typedef enum {
    CT_REC_OK = 0,         /* the whole time asked for was recorded */
    CT_REC_TRUNCATED = 1,  /* the session ended before its time, unexplained */
    CT_REC_STOPPED = 2,    /* the user stopped it */
    CT_REC_CAPPED = 3      /* the size cap stopped it */
} ct_rec_status;

const char *ct_rec_status_text(ct_rec_status s);

/* Stopping a recording.
 *
 * This decision lives here, away from Windows, because it can then be run
 * against a mocked session and proven instead of hoped for. The rule that
 * matters: the size of the file on disk never stops anything. A sequential
 * trace file is larger than the events in it, and comparing the file to the cap
 * ended a 60 s recording and a 10 s recording at the same 4.5 s. Only the
 * clock, the bytes the session says it flushed, and a stop signal can stop a
 * recording. */
typedef struct {
    int      seconds;        /* the duration that was asked for */
    unsigned cap_mb;         /* the hard ceiling; ETW enforces it as well */
    int      have_data;      /* the session reported a usable buffer size */
    unsigned buffer_size;    /* bytes per buffer, from the session */
    uint64_t buffers_written;
    uint64_t data_bytes;     /* buffers written x buffer size */
    uint64_t file_bytes;     /* the file on disk, for reporting only */
    uint64_t events_lost, buffers_lost;
    double   span_s;         /* how much of it the trace itself covers */
    uint64_t allocated_bytes; /* what the file actually occupies on disk */
    double   stall_s;        /* when the session stopped writing, 0 if never */
    int      was_running;    /* the session was still alive when the stop was asked */
    int      signalled;      /* Ctrl+C or the window closed */
    int      watchdog;       /* the deadline thread gave up on us */
} ct_stop_state;

typedef enum {
    CT_GO = 0,
    CT_STOP_TIME,        /* the duration was reached */
    CT_STOP_SIGNAL,      /* Ctrl+C */
    CT_STOP_CAP,         /* the data hit the cap */
    CT_STOP_WATCHDOG     /* something hung and the deadline thread stopped it */
} ct_stop;

/* Copy per-class counts into a result, biggest by bytes first, and set the
 * total. Portable so the ordering and the total can be tested off Windows. */
void        ct_classes_set(ct_result *r, const ct_class *in, size_t n);

ct_stop     ct_stop_decide(double elapsed_s, const ct_stop_state *s);
const char *ct_stop_why(ct_stop d);
void        ct_stop_lines(ct_buf *out, double elapsed_s, const ct_stop_state *s);

/* Windows layer (etw.c, services.c). */
/* Returns CT_REC_OK, CT_REC_TRUNCATED, CT_REC_STOPPED or CT_REC_CAPPED, or -1 on
 * an error. Truncation is reported even when no file limit was asked for. */
int  ct_record_idle(const wchar_t *etl, int seconds, unsigned max_mb, unsigned file_limit_mb,
                    char *err, size_t errlen);
/* The size Windows should be allowed to reserve for a recording of this length.
 * Left to itself, Windows reserved 3920 MB for a one minute idle trace, because
 * it sizes the file from the event rate rather than from the data. */
/* EVENT_TRACE_PROPERTIES.BufferSize and the trace header's BufferSize are in
 * kilobytes; everything else in this program works in bytes. */
unsigned ct_buffer_bytes(unsigned kb);
/* How the last recording ended: a ct_rec_status value. */
int  ct_last_recording_status(void);
int  ct_analyze_etl(const wchar_t *etl, ct_result *r, char *err, size_t errlen);
int  ct_probe_etl(const wchar_t *etl, ct_buf *out, char *err, size_t errlen);
void ct_services_annotate(ct_result *r);
void ct_names_from_live(ct_result *r);
void ct_attribute_drivers(ct_result *r);
int  ct_drivers_from_live(ct_module **out, size_t *out_n);
void ct_services_annotate_drivers(ct_result *r);
int  ct_boot_prepare(char *err, size_t errlen);
int  ct_boot_stop(const wchar_t *etl, char *err, size_t errlen);
int  ct_run_wpr(const wchar_t *args, int quiet, char *err, size_t errlen);
int  ct_stop_session(char *err, size_t errlen);
int  ct_watchdog_main(unsigned parent_pid, int seconds, unsigned max_mb, const wchar_t *etl);
unsigned long long ct_file_bytes(const wchar_t *path);
/* Ask a recording that is running in this process to stop, the same way Ctrl+C
 * does. The window calls this when it is closing, so closing the window can
 * never leave a trace session behind. */
void ct_record_cancel(void);
int  ct_gui_main(void);
int  ct_gui_selftest(void);
int  ct_is_elevated(void);
/* Delete recorded traces from the user's trace folder, older than `days` days
 * (0 = all). Returns the number deleted, or -1 if the folder could not be read. */
int  ct_clean_traces(int days);

#endif /* COSTTRACE_H */
