/* etw.c - recording and decoding on Windows.
 *
 * Two jobs:
 *   1. Record. For a period of idle we start the NT Kernel Logger ourselves
 *      (no install, no ADK). For a boot trace the recording has to begin
 *      before any of our code runs, so boot-prep hands that to wpr.exe, which
 *      ships inside Windows 10 and needs no ADK either.
 *   2. Decode. OpenTrace/ProcessTrace over the .etl, translate the classic
 *      kernel events into ct_event, and let core.c do the arithmetic.
 *
 * Event layouts below come from the MOF class definitions as implemented in
 * Microsoft's own reader (perfview, src/TraceEvent/Parsers/KernelTraceEventParser.cs):
 *   Thread   class 3d6fa8d1-fe05-11d0-9dda-00c04fd7ba7c
 *     type 1 Start, 2 Stop, 3 DCStart, 4 DCStop, 36 CSwitch
 *     CSwitch payload (v2, 24 bytes): uint32 NewThreadId, uint32 OldThreadId, ...
 *   Process  class 3d6fa8d0-fe05-11d0-9dda-00c04fd7ba7c
 *     type 1 Start, 2 Stop, 3 DCStart, 4 DCStop
 *   Image    class 2cb15d1d-5fc1-11d2-abe1-00a0c911f518
 *     type 10 Load, 3 DCStart
 *     payload: uint64 ImageBase, uint32 ImageSize, uint32 ProcessId, ...
 *   PerfInfo class ce1dbfb4-137e-4da6-87b0-3f59aa102cbc
 *     type 68 DPC, 50/67 ISR, 66 ThreadedDPC, 69 TimerDPC
 *     payload: int64 InitialTimeQPC, uint64 Routine
 *
 * Where a field offset depends on the event version, every plausible offset is
 * tried and the result is validated as an image name, so a version we did not
 * anticipate degrades to "pid:1234" instead of to a wrong name.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <evntrace.h>
#include <evntcons.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "costtrace.h"

#ifndef EVENT_TRACE_FLAG_CSWITCH
#define EVENT_TRACE_FLAG_CSWITCH 0x00000010
#endif
#ifndef EVENT_HEADER_FLAG_CLASSIC_HEADER
#define EVENT_HEADER_FLAG_CLASSIC_HEADER 0x00000100
#endif
#ifndef PROCESS_TRACE_MODE_RAW_TIMESTAMP
#define PROCESS_TRACE_MODE_RAW_TIMESTAMP 0x00000004
#endif

static const GUID G_PROCESS = {0x3d6fa8d0, 0xfe05, 0x11d0,
                               {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
static const GUID G_THREAD = {0x3d6fa8d1, 0xfe05, 0x11d0,
                              {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
static const GUID G_IMAGE = {0x2cb15d1d, 0x5fc1, 0x11d2,
                             {0xab, 0xe1, 0x00, 0xa0, 0xc9, 0x11, 0xf5, 0x18}};
static const GUID G_PERFINFO = {0xce1dbfb4, 0x137e, 0x4da6,
                                {0x87, 0xb0, 0x3f, 0x59, 0xaa, 0x10, 0x2c, 0xbc}};

static ct_engine *g_engine;
static volatile LONG g_stop;

/* Probe mode: count what is actually in a trace instead of attributing it, so a
 * trace that does not parse can be diagnosed from one run. */
#define CT_PROBE_MAX 64
typedef struct {
    GUID     guid;
    int      type;
    int      ver;
    uint64_t count;
    uint64_t bytes;
    uint16_t minlen, maxlen;
} probe_row;

static int       g_probe_mode;   /* 0 off, 1 probe only, 2 count alongside analysis */
static probe_row g_probe[CT_PROBE_MAX];
static size_t    g_probe_n;

/* ------------------------------------------------------------------ */
/* error text                                                          */
/* ------------------------------------------------------------------ */

static void set_err(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (!err || !cap) return;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static void win_err(char *err, size_t cap, const char *what, DWORD code)
{
    wchar_t wbuf[512];
    char buf[1024];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, code, 0, wbuf, 512, NULL);
    if (n) {
        WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, buf, sizeof(buf), NULL, NULL);
        /* strip trailing newline */
        {
            size_t l = strlen(buf);
            while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = 0;
        }
        set_err(err, cap, "%s (Windows error %lu: %s)", what, (unsigned long)code, buf);
    } else {
        set_err(err, cap, "%s (Windows error %lu)", what, (unsigned long)code);
    }
}

int ct_is_elevated(void)
{
    HANDLE tok;
    TOKEN_ELEVATION el;
    DWORD sz = sizeof(el);
    int admin = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    if (GetTokenInformation(tok, TokenElevation, &el, sz, &sz)) admin = el.TokenIsElevated ? 1 : 0;
    CloseHandle(tok);
    return admin;
}

/* ------------------------------------------------------------------ */
/* payload helpers                                                     */
/* ------------------------------------------------------------------ */

static uint32_t rd_u32(const unsigned char *d, uint16_t len, int off)
{
    uint32_t v = 0;
    if (off < 0 || (size_t)off + 4 > (size_t)len) return 0;
    memcpy(&v, d + off, 4);
    return v;
}

static uint64_t rd_u64(const unsigned char *d, uint16_t len, int off)
{
    uint64_t v = 0;
    if (off < 0 || (size_t)off + 8 > (size_t)len) return 0;
    memcpy(&v, d + off, 8);
    return v;
}

/* Null-terminated UTF-8 string inside the payload, copied as-is. */
static int rd_utf8(const unsigned char *d, uint16_t len, int off, char *out, size_t cap)
{
    size_t i;
    if (off < 0 || (size_t)off >= (size_t)len) return 0;
    for (i = 0; off + (int)i < (int)len && i + 1 < cap && i < 256; i++) {
        unsigned char c = d[off + i];
        if (c == 0) break;
        if (c < 0x20 || c == 0x7f) return 0;   /* not text: wrong offset */
        out[i] = (char)c;
    }
    out[i] = 0;
    return (int)i;
}

static void base_name(const char *path, char *out, size_t cap)
{
    const char *p = path, *q;
    for (q = path; *q; q++) if (*q == '\\' || *q == '/') p = q + 1;
    snprintf(out, cap, "%s", p);
}

/* Does this look like a program image rather than a fragment of something else? */
static int looks_like_image(const char *s)
{
    size_t n = strlen(s);
    const char *dot;
    if (n < 4 || n > 240) return 0;
    dot = strrchr(s, '.');
    if (!dot) return 0;
    return _stricmp(dot, ".exe") == 0 || _stricmp(dot, ".dll") == 0 ||
           _stricmp(dot, ".sys") == 0 || _stricmp(dot, ".com") == 0 ||
           _stricmp(dot, ".cpl") == 0 || _stricmp(dot, ".drv") == 0 ||
           _stricmp(dot, ".ocx") == 0 || _stricmp(dot, ".efi") == 0;
}

/* A TOKEN_USER/SID blob sits before the image name in newer Process layouts. */
static int skip_sid(const unsigned char *d, uint16_t len, int off)
{
    uint32_t first = rd_u32(d, len, off);
    int count;
    if (first == 0) return off + 4;
    if ((size_t)off + 16 + 8 > (size_t)len) return off;
    count = d[off + 16 + 1];
    return off + 16 + 8 + 4 * count;
}

/* For classic (MOF) events ETW fills EventDescriptor.Id with the event Type,
 * which is what Microsoft's reader dispatches on; Opcode carries the same value
 * on some builds, so either one identifies the event. */
static int ev_type(const EVENT_HEADER *h)
{
    return h->EventDescriptor.Id ? (int)h->EventDescriptor.Id : (int)h->EventDescriptor.Opcode;
}

/* ------------------------------------------------------------------ */
/* decoders                                                            */
/* ------------------------------------------------------------------ */

static void dec_process(ct_engine *e, const EVENT_HEADER *h,
                        const unsigned char *d, uint16_t len)
{
    ct_event ev;
    int ver = (int)(int)h->EventDescriptor.Version;
    char name[CT_MAX_NAME];
    int offs[4];
    int n = 0, i;

    memset(&ev, 0, sizeof(ev));
    ev.kind = (ev_type(h) == 1) ? CT_EV_PROCESS_START : CT_EV_PROCESS_RUNDOWN;
    ev.ts = (int64_t)h->TimeStamp.QuadPart;
    ev.pid = h->ProcessId;
    ev.tid = CT_TID_UNKNOWN;

    if (ver >= 1) {
        uint32_t p = rd_u32(d, len, 8);
        if (p) ev.pid = p;
    } else if (len >= 8) {
        uint64_t p = rd_u64(d, len, 0);
        if (p) ev.pid = (uint32_t)p;
    }
    if (ev.pid == CT_PID_UNKNOWN) return;

    /* Candidate offsets for ImageFileName, newest layout first. */
    if (ver >= 4) offs[n++] = skip_sid(d, len, 36);
    offs[n++] = (ver >= 3) ? 36 : 28;
    offs[n++] = (ver >= 3) ? 32 : 24;
    offs[n++] = 20;

    name[0] = 0;
    for (i = 0; i < n; i++) {
        char raw[300];
        if (!rd_utf8(d, len, offs[i], raw, sizeof(raw))) continue;
        if (looks_like_image(raw)) { base_name(raw, name, sizeof(name)); break; }
    }
    ev.name = name[0] ? name : NULL;
    ct_engine_feed(e, &ev);
}

static void dec_thread(ct_engine *e, const EVENT_HEADER *h,
                       const unsigned char *d, uint16_t len)
{
    ct_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = (ev_type(h) == 1) ? CT_EV_THREAD_START : CT_EV_THREAD_RUNDOWN;
    ev.ts = (int64_t)h->TimeStamp.QuadPart;
    ev.pid = h->ProcessId;
    ev.tid = rd_u32(d, len, 4);
    if (ev.tid == 0 || ev.tid == CT_TID_UNKNOWN) ev.tid = h->ThreadId;
    if (ev.tid == CT_TID_UNKNOWN) return;
    if (ev.pid == CT_PID_UNKNOWN) {
        uint32_t p = rd_u32(d, len, 0);
        if (p) ev.pid = p;
    }
    ct_engine_feed(e, &ev);
}

static void dec_cswitch(ct_engine *e, const EVENT_HEADER *h,
                        const unsigned char *d, uint16_t len,
                        unsigned cpu)
{
    ct_event ev;
    if (len < 8) return;
    memset(&ev, 0, sizeof(ev));
    ev.kind = CT_EV_CSWITCH;
    ev.ts = (int64_t)h->TimeStamp.QuadPart;
    ev.pid = h->ProcessId;              /* the thread being switched in */
    ev.new_tid = rd_u32(d, len, 0);
    ev.old_tid = rd_u32(d, len, 4);
    ev.tid = h->ThreadId;
    if (ev.tid == CT_TID_UNKNOWN || ev.tid == 0) ev.tid = ev.new_tid;
    if (ev.new_tid == 0 && ev.tid != 0) ev.new_tid = ev.tid;
    ev.cpu = cpu;
    ct_engine_feed(e, &ev);
}

static void dec_image(ct_engine *e, const EVENT_HEADER *h,
                      const unsigned char *d, uint16_t len)
{
    ct_event ev;
    int ver = (int)(int)h->EventDescriptor.Version;
    int nameoff;
    wchar_t wname[300];
    char name[CT_MAX_NAME];
    uint64_t base = rd_u64(d, len, 0);
    uint32_t size = rd_u32(d, len, 8);
    uint32_t pid;

    memset(&ev, 0, sizeof(ev));
    ev.kind = CT_EV_IMAGE_LOAD;
    ev.ts = (int64_t)h->TimeStamp.QuadPart;
    ev.pid = h->ProcessId;
    ev.addr = base;
    ev.size = size;

    if (ver >= 1) {
        uint32_t p = rd_u32(d, len, 16);
        if (p || h->ProcessId == CT_PID_UNKNOWN) ev.pid = p;
    }
    pid = ev.pid;
    ev.kernel_image = (pid == 0) ? 1 : 0;

    if (ver >= 2) nameoff = 56;
    else if (ver == 1) nameoff = 20;
    else nameoff = 12;

    /* the file name is a counted UTF-16 string: uint16 length, then chars */
    if ((size_t)nameoff + 2 <= (size_t)len) {
        uint16_t chars = (uint16_t)(d[nameoff] | (d[nameoff + 1] << 8));
        int off = nameoff + 2;
        int maxc = (int)((len - off) / 2);
        if (chars > 0 && chars <= 260 && chars <= maxc) {
            int i;
            for (i = 0; i < chars && i < 299; i++) {
                wname[i] = (wchar_t)(d[off + 2 * i] | (d[off + 2 * i + 1] << 8));
            }
            wname[i] = 0;
            {
                char full[600];
                WideCharToMultiByte(CP_UTF8, 0, wname, -1, full, sizeof(full), NULL, NULL);
                base_name(full, name, sizeof(name));
                ev.name = name;
            }
        }
    }
    ct_engine_feed(e, &ev);
}

static void dec_perfinfo(ct_engine *e, const EVENT_HEADER *h,
                         const unsigned char *d, uint16_t len)
{
    ct_event ev;
    uint8_t type = ev_type(h);
    if (type != 68 && type != 50 && type != 67 && type != 69 && type != 66) return;
    if (len < 16) return;
    if (type == 66) return;    /* ThreadedDPC runs on a thread: already counted */
    memset(&ev, 0, sizeof(ev));
    ev.kind = (type == 68 || type == 69) ? CT_EV_DPC : CT_EV_ISR;
    ev.ts = (int64_t)h->TimeStamp.QuadPart;
    ev.start_ts = (int64_t)rd_u64(d, len, 0);
    ev.addr = rd_u64(d, len, 8);
    ct_engine_feed(e, &ev);
}

static int guid_eq(const GUID *a, const GUID *b)
{
    return a->Data1 == b->Data1 && a->Data2 == b->Data2 && a->Data3 == b->Data3 &&
           memcmp(a->Data4, b->Data4, 8) == 0;
}

static void probe_record(const EVENT_HEADER *h, uint16_t len);
static const char *probe_class_name(const GUID *g);

static VOID WINAPI on_event(PEVENT_RECORD rec)
{
    const EVENT_HEADER *h = &rec->EventHeader;
    const unsigned char *d = (const unsigned char *)rec->UserData;
    uint16_t len = (uint16_t)rec->UserDataLength;
    unsigned cpu = rec->BufferContext.ProcessorNumber;
    const GUID *g = &h->ProviderId;

    if (d == NULL) len = 0;
    if (g_probe_mode == 1) { probe_record(h, len); return; }
    if (g_probe_mode == 2) probe_record(h, len);
    if (!g_engine) return;

    if (guid_eq(g, &G_THREAD)) {
        if (ev_type(h) == 36) dec_cswitch(g_engine, h, d, len, cpu);
        else if (ev_type(h) == 1 || ev_type(h) == 3) dec_thread(g_engine, h, d, len);
    } else if (guid_eq(g, &G_PROCESS)) {
        if (ev_type(h) == 1 || ev_type(h) == 3) dec_process(g_engine, h, d, len);
    } else if (guid_eq(g, &G_IMAGE)) {
        if (ev_type(h) == 10 || ev_type(h) == 3) dec_image(g_engine, h, d, len);
    } else if (guid_eq(g, &G_PERFINFO)) {
        dec_perfinfo(g_engine, h, d, len);
    }
}

/* ------------------------------------------------------------------ */
/* analyze                                                            */
/* ------------------------------------------------------------------ */

int ct_analyze_etl(const wchar_t *etl, ct_result *r, char *err, size_t errlen)
{
    EVENT_TRACE_LOGFILEW lf;
    TRACEHANDLE th;
    ct_engine *e;
    int ncpu;
    int64_t freq;
    DWORD rc;

    memset(&lf, 0, sizeof(lf));
    lf.LoggerName = NULL;
    lf.LogFileName = (LPWSTR)etl;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    lf.EventRecordCallback = on_event;

    th = OpenTraceW(&lf);
    if (th == INVALID_PROCESSTRACE_HANDLE) {
        win_err(err, errlen, "cannot open the trace file", GetLastError());
        return -1;
    }

    ncpu = (int)lf.LogfileHeader.NumberOfProcessors;
    if (ncpu <= 0) ncpu = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (ncpu <= 0) ncpu = 1;
    freq = (int64_t)lf.LogfileHeader.PerfFreq.QuadPart;
    if (freq <= 0) freq = 10000000LL;

    e = ct_engine_new(ncpu, freq);
    if (!e) {
        CloseTrace(th);
        set_err(err, errlen, "out of memory");
        return -1;
    }

    g_engine = e;
    g_probe_mode = 2;
    g_probe_n = 0;
    rc = ProcessTrace(&th, 1, NULL, NULL);
    g_probe_mode = 0;
    g_engine = NULL;
    CloseTrace(th);

    if (rc != ERROR_SUCCESS && rc != ERROR_CANCELLED) {
        ct_engine_free(e);
        win_err(err, errlen, "cannot read the trace", rc);
        return -1;
    }


    /* The timestamps decide the clock. A trace recorded by another tool can
     * carry a different clock than the frequency in its header, and then every
     * duration would be wrong by that factor. If the two disagree about how
     * long the trace lasted, believe the timestamps. */
    {
        int64_t stated = freq;
        double wall_sec = (double)((int64_t)lf.LogfileHeader.EndTime.QuadPart -
                                   (int64_t)lf.LogfileHeader.StartTime.QuadPart) / 1e7;
        int64_t span = ct_engine_span(e);
        int recal = 0;
        if (ct_calibrate_freq(span, wall_sec, &freq)) {
            ct_engine_set_freq(e, freq);
            recal = 1;
        }
        ct_engine_finish(e, r);
        r->freq_recalibrated = recal;
        if (recal) r->freq_stated = stated;
        r->session_sec = (double)((int64_t)lf.LogfileHeader.EndTime.QuadPart -
                                  (int64_t)lf.LogfileHeader.StartTime.QuadPart) / 1e7;
        r->covered_sec = ct_wall_ms(r) / 1000.0;
    }
    ct_engine_free(e);

    /* The per-class counts, handed over last: ct_engine_finish() zeroes the
     * whole result before filling it, so anything set before it is wiped. This
     * is why 0.1.7's first build printed no class table on Windows. */
    if (g_probe_n) {
        size_t i;
        ct_class *cl = (ct_class *)calloc(g_probe_n, sizeof(ct_class));
        if (cl) {
            for (i = 0; i < g_probe_n; i++) {
                const char *nm = probe_class_name(&g_probe[i].guid);
                snprintf(cl[i].name, sizeof(cl[i].name), "%s", nm);
                cl[i].type = g_probe[i].type;
                cl[i].count = g_probe[i].count;
                cl[i].bytes = g_probe[i].bytes;
            }
            ct_classes_set(r, cl, g_probe_n);
            free(cl);
        }
    }
    r->file_bytes = ct_file_bytes(etl);
    return 0;
}

/* ------------------------------------------------------------------ */
/* probe                                                              */
/* ------------------------------------------------------------------ */

static void guid_str(const GUID *g, char *out, size_t cap)
{
    snprintf(out, cap, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             (unsigned long)g->Data1, g->Data2, g->Data3,
             g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3],
             g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

static const GUID G_MEMORY = {0x3d6fa8d3, 0xfe05, 0x11d0,
                              {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
static const GUID G_DISKIO = {0x3d6fa8d4, 0xfe05, 0x11d0,
                              {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
static const GUID G_REGISTRY = {0xae53722e, 0xc863, 0x11d2,
                                {0x86, 0x59, 0x00, 0xc0, 0x4f, 0xa3, 0x21, 0xa1}};
static const GUID G_FILEIO = {0x90cbdc39, 0x4a3e, 0x11d1,
                              {0x84, 0xf4, 0x00, 0x00, 0xf8, 0x04, 0x64, 0xe3}};
static const GUID G_TCPIP = {0x9a280ac0, 0xc8e0, 0x11d1,
                             {0x84, 0xe2, 0x00, 0xc0, 0x4f, 0xb9, 0x98, 0xa2}};
static const GUID G_UDPIP = {0xbf3a50c5, 0xa9c9, 0x4988,
                             {0xa0, 0x05, 0x2d, 0xf0, 0xb7, 0xc8, 0x0f, 0x80}};
static const GUID G_SPLITIO = {0xd837ca92, 0x12b9, 0x44a5,
                               {0xad, 0x6a, 0x3a, 0x65, 0xb3, 0x57, 0x8a, 0xa8}};
static const GUID G_SYSCONFIG = {0x01853a65, 0x418f, 0x4f36,
                                 {0xae, 0xfc, 0xdc, 0x0f, 0x1d, 0x2f, 0xd2, 0x35}};
static const GUID G_EVENTTRACE = {0x68fdd900, 0x4a3e, 0x11d1,
                                  {0x84, 0xf4, 0x00, 0x00, 0xf8, 0x04, 0x64, 0xe3}};

static const char *probe_class_name(const GUID *g)
{
    if (guid_eq(g, &G_THREAD)) return "Thread";
    if (guid_eq(g, &G_PROCESS)) return "Process";
    if (guid_eq(g, &G_IMAGE)) return "Image";
    if (guid_eq(g, &G_PERFINFO)) return "PerfInfo";
    if (guid_eq(g, &G_MEMORY)) return "Memory (page faults)";
    if (guid_eq(g, &G_DISKIO)) return "DiskIO";
    if (guid_eq(g, &G_REGISTRY)) return "Registry";
    if (guid_eq(g, &G_FILEIO)) return "FileIO";
    if (guid_eq(g, &G_TCPIP)) return "TCPIP";
    if (guid_eq(g, &G_UDPIP)) return "UDPIP";
    if (guid_eq(g, &G_SPLITIO)) return "SplitIO";
    if (guid_eq(g, &G_SYSCONFIG)) return "SystemConfig";
    if (guid_eq(g, &G_EVENTTRACE)) return "EventTrace";
    return "other";
}

static void probe_record(const EVENT_HEADER *h, uint16_t len)
{
    size_t i;
    int type = ev_type(h);
    for (i = 0; i < g_probe_n; i++) {
        if (g_probe[i].type == type && guid_eq(&g_probe[i].guid, &h->ProviderId)) {
            g_probe[i].count++;
            /* The record's own size field: the whole record as it sits in the
             * file, padding included. Not an estimate. */
            g_probe[i].bytes += (uint64_t)(h->Size ? h->Size : len + sizeof(EVENT_HEADER));
            if (len < g_probe[i].minlen) g_probe[i].minlen = len;
            if (len > g_probe[i].maxlen) g_probe[i].maxlen = len;
            return;
        }
    }
    if (g_probe_n >= CT_PROBE_MAX) return;
    g_probe[g_probe_n].guid = h->ProviderId;
    g_probe[g_probe_n].type = type;
    g_probe[g_probe_n].ver = (int)h->EventDescriptor.Version;
    g_probe[g_probe_n].count = 1;
    g_probe[g_probe_n].bytes = (uint64_t)(h->Size ? h->Size : len + sizeof(EVENT_HEADER));
    g_probe[g_probe_n].minlen = len;
    g_probe[g_probe_n].maxlen = len;
    g_probe_n++;
}

static void local_time(LARGE_INTEGER ft, wchar_t *out, size_t cap)
{
    FILETIME f;
    SYSTEMTIME st, lt;
    f.dwLowDateTime = ft.LowPart;
    f.dwHighDateTime = (DWORD)ft.HighPart;
    if (!FileTimeToSystemTime(&f, &st) || !SystemTimeToTzSpecificLocalTime(NULL, &st, &lt)) {
        wcscpy(out, L"?");
        return;
    }
    _snwprintf(out, cap, L"%04d-%02d-%02d %02d:%02d:%02d", lt.wYear, lt.wMonth, lt.wDay,
               lt.wHour, lt.wMinute, lt.wSecond);
}

int ct_probe_etl(const wchar_t *etl, ct_buf *out, char *err, size_t errlen)
{
    EVENT_TRACE_LOGFILEW lf;
    TRACEHANDLE th;
    DWORD rc;
    size_t i, j;
    int have_cswitch = 0;
    uint64_t cswitch_count = 0;
    wchar_t start[32], end[32];

    memset(&lf, 0, sizeof(lf));
    lf.LogFileName = (LPWSTR)etl;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    lf.EventRecordCallback = on_event;

    g_probe_mode = 1;
    g_probe_n = 0;
    th = OpenTraceW(&lf);
    if (th == INVALID_PROCESSTRACE_HANDLE) {
        g_probe_mode = 0;
        win_err(err, errlen, "cannot open the trace file", GetLastError());
        return -1;
    }
    rc = ProcessTrace(&th, 1, NULL, NULL);
    CloseTrace(th);
    g_probe_mode = 0;
    if (rc != ERROR_SUCCESS && rc != ERROR_CANCELLED) {
        win_err(err, errlen, "cannot read the trace", rc);
        return -1;
    }

    local_time(lf.LogfileHeader.StartTime, start, 32);
    local_time(lf.LogfileHeader.EndTime, end, 32);
    ct_buf_addf(out, "Trace: %ls\n", etl);
    ct_buf_addf(out, "CPUs %lu   pointer size %lu   QPC frequency %lld Hz\n",
                (unsigned long)lf.LogfileHeader.NumberOfProcessors,
                (unsigned long)lf.LogfileHeader.PointerSize,
                (long long)lf.LogfileHeader.PerfFreq.QuadPart);
    ct_buf_addf(out, "From %ls to %ls\n\n", start, end);

    /* biggest first */
    for (i = 0; i + 1 < g_probe_n; i++) {
        for (j = i + 1; j < g_probe_n; j++) {
            if (g_probe[j].count > g_probe[i].count) {
                probe_row t = g_probe[i];
                g_probe[i] = g_probe[j];
                g_probe[j] = t;
            }
        }
    }

    ct_buf_addf(out, "CLASS      TYPE  VER        COUNT  PAYLOAD  PROVIDER GUID\n");
    for (i = 0; i < g_probe_n; i++) {
        char g[40];
        guid_str(&g_probe[i].guid, g, sizeof(g));
        ct_buf_addf(out, "%-10s %4d  %3d  %12llu  %3u-%-3u  %s\n",
                    probe_class_name(&g_probe[i].guid), g_probe[i].type, g_probe[i].ver,
                    (unsigned long long)g_probe[i].count,
                    g_probe[i].minlen, g_probe[i].maxlen, g);
        if (guid_eq(&g_probe[i].guid, &G_THREAD) && g_probe[i].type == 36) {
            have_cswitch = 1;
            cswitch_count = g_probe[i].count;
        }
    }

    ct_buf_addf(out, "\n");
    if (have_cswitch) {
        ct_buf_addf(out, "Context switch events: found (%llu). This trace can be attributed.\n",
                    (unsigned long long)cswitch_count);
    } else {
        ct_buf_addf(out,
            "Context switch events: NOT FOUND.\n"
            "Nothing can be attributed from this trace. Record with `costtrace idle` or\n"
            "with the CostTrace boot profile, which turn them on.\n");
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* record                                                             */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* session control                                                     */
/* ------------------------------------------------------------------ */

/* Stop the kernel logger by name rather than by handle, so this works from the
 * watchdog thread, from a Ctrl+C handler, and after the handle is gone. */
static ULONG stop_kernel_session(void)
{
    EVENT_TRACE_PROPERTIES props;
    memset(&props, 0, sizeof(props));
    props.Wnode.BufferSize = sizeof(props);
    props.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    return ControlTraceW(0, KERNEL_LOGGER_NAMEW, &props, EVENT_TRACE_CONTROL_STOP);
}

static int kernel_session_running(void)
{
    EVENT_TRACE_PROPERTIES props;
    memset(&props, 0, sizeof(props));
    props.Wnode.BufferSize = sizeof(props);
    props.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    return ControlTraceW(0, KERNEL_LOGGER_NAMEW, &props, EVENT_TRACE_CONTROL_QUERY) == ERROR_SUCCESS;
}

unsigned long long ct_file_bytes(const wchar_t *path)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!path || !GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return 0;
    return ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
}

int ct_stop_session(char *err, size_t errlen)
{
    int was = kernel_session_running();
    char tmp[256];

    if (was) {
        ULONG rc = stop_kernel_session();
        if (rc != ERROR_SUCCESS && rc != ERROR_WMI_INSTANCE_NOT_FOUND) {
            win_err(err, errlen, "cannot stop the trace session", rc);
            return -1;
        }
    }
    /* an armed boot trace is a session too */
    ct_run_wpr(L"-boottrace -cancelboot", 1, tmp, sizeof(tmp));
    return was ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* record                                                             */
/* ------------------------------------------------------------------ */

static PEVENT_TRACE_PROPERTIES props_alloc(const wchar_t *name, const wchar_t *file,
                                           unsigned file_limit_mb, size_t *out_size)
{
    size_t namelen = (wcslen(name) + 1) * sizeof(wchar_t);
    size_t filelen = file ? (wcslen(file) + 1) * sizeof(wchar_t) : 0;
    size_t total = sizeof(EVENT_TRACE_PROPERTIES) + namelen + filelen;
    PEVENT_TRACE_PROPERTIES p = (PEVENT_TRACE_PROPERTIES)calloc(1, total);
    if (!p) return NULL;
    p->Wnode.BufferSize = (ULONG)total;
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->Wnode.ClientContext = 1;                 /* QPC timestamps */
    /* A limit of zero leaves the size to Windows, which reserves a file of its own
     * choosing (320 to 368 MB on the machines seen so far). A limit makes the file
     * exactly that size. Either way the file is a reservation, not the data, and in
     * sequential mode Windows may stop writing when it decides the file is full,
     * so this is a switch the caller sets on purpose. */
    p->MaximumFileSize = file_limit_mb;
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    p->LogFileNameOffset = file ? (ULONG)(sizeof(EVENT_TRACE_PROPERTIES) + namelen) : 0;
    memcpy((char *)p + p->LoggerNameOffset, name, namelen);
    if (file) memcpy((char *)p + p->LogFileNameOffset, file, filelen);
    *out_size = total;
    return p;
}

typedef struct {
    int seconds;
    volatile LONG done;
    volatile LONG reason;   /* 0 time up, 1 Ctrl+C, 2 watchdog, 3 window closed */
} rec_state;

static rec_state *g_rec;
static int g_last_stalled;

/* Ask a recording in this process to stop, the same way Ctrl+C does. The window
 * calls this when it closes, so closing the window cannot leave a session. */
int ct_last_recording_status(void)
{
    return g_last_stalled;
}

void ct_record_cancel(void)
{
    if (!g_rec) return;
    InterlockedExchange(&g_rec->reason, 3);
    if (InterlockedExchange(&g_rec->done, 1) == 0) stop_kernel_session();
}

/* The session must end even if the wait loop is stuck or the console is gone,
 * so a second thread owns the deadline. */
static DWORD WINAPI watchdog_proc(LPVOID p)
{
    rec_state *st = (rec_state *)p;
    DWORD t0 = GetTickCount();
    DWORD limit = (DWORD)(st->seconds + 15) * 1000u;
    for (;;) {
        if (InterlockedCompareExchange(&st->done, 1, 1) == 1) return 0;
        if ((DWORD)(GetTickCount() - t0) >= limit) break;
        Sleep(100);
    }
    if (InterlockedExchange(&st->done, 1) == 0) {
        InterlockedExchange(&st->reason, 2);
        stop_kernel_session();
    }
    return 0;
}

static BOOL WINAPI on_ctrl(DWORD type)
{
    if (!g_rec) return FALSE;
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        InterlockedExchange(&g_rec->reason, 1);
        break;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        InterlockedExchange(&g_rec->reason, 3);
        break;
    default:
        return FALSE;
    }
    if (InterlockedExchange(&g_rec->done, 1) == 0) stop_kernel_session();
    Sleep(400);    /* let ETW finish writing before Windows ends the process */
    return TRUE;
}

typedef struct {
    ULONG buffer_size, min_buffers, max_buffers, maximum_file_size;
    ULONG log_file_mode, flush_timer, enable_flags;
    ULONG buffers_written, events_lost, log_buffers_lost, number_of_buffers;
    int64_t start_time, end_time;   /* the trace's own clock, 100 ns, from the file header */
} session_state;

static int session_query(session_state *st)
{
    memset(st, 0, sizeof(*st));
    /* QUERY wants room for the logger name after the fixed part. A stack-sized
     * buffer with no name space fails, which is how the "data written" line went
     * missing from 0.1.6: the query never answered, and the caller quietly had
     * no numbers to print. */
    size_t nlen = (wcslen(KERNEL_LOGGER_NAMEW) + 1) * sizeof(wchar_t);
    size_t total = sizeof(EVENT_TRACE_PROPERTIES) + nlen;
    PEVENT_TRACE_PROPERTIES p = (PEVENT_TRACE_PROPERTIES)calloc(1, total);
    ULONG rc;
    if (!p) return -1;
    p->Wnode.BufferSize = (ULONG)total;
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    rc = ControlTraceW(0, KERNEL_LOGGER_NAMEW, p, EVENT_TRACE_CONTROL_QUERY);
    if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) { free(p); return -1; }
    st->buffer_size = ct_buffer_bytes(p->BufferSize);   /* the query answers in KB */
    st->min_buffers = p->MinimumBuffers;
    st->max_buffers = p->MaximumBuffers;
    st->maximum_file_size = p->MaximumFileSize;
    st->log_file_mode = p->LogFileMode;
    st->flush_timer = p->FlushTimer;
    st->enable_flags = p->EnableFlags;
    st->buffers_written = p->BuffersWritten;
    st->events_lost = p->EventsLost;
    st->log_buffers_lost = p->LogBuffersLost;
    st->number_of_buffers = p->NumberOfBuffers;
    free(p);
    return st->buffer_size ? 0 : -1;
}

/* The counters, from the trace file's own header. A written file always has
 * them, so the report has real numbers even when the session query fails. */
static int etl_header(const wchar_t *path, session_state *st)
{
    EVENT_TRACE_LOGFILEW lf;
    TRACEHANDLE th;
    memset(st, 0, sizeof(*st));
    memset(&lf, 0, sizeof(lf));
    /* Opening a file: the file name only. A logger name here asks Windows for a
     * session, which is not what this is. */
    lf.LogFileName = (LPWSTR)path;
    lf.ProcessTraceMode = 0;
    th = OpenTraceW(&lf);
    if (th == INVALID_PROCESSTRACE_HANDLE) return -1;
    st->buffer_size = ct_buffer_bytes(lf.LogfileHeader.BufferSize);   /* KB in the header too */
    st->buffers_written = lf.LogfileHeader.BuffersWritten;
    st->events_lost = lf.LogfileHeader.EventsLost;
    st->log_buffers_lost = lf.LogfileHeader.BuffersLost;
    st->maximum_file_size = lf.LogfileHeader.MaximumFileSize;
    st->log_file_mode = lf.LogfileHeader.LogFileMode;
    st->start_time = lf.LogfileHeader.StartTime.QuadPart;
    st->end_time = lf.LogfileHeader.EndTime.QuadPart;
    CloseTrace(th);
    return st->buffer_size ? 0 : -1;
}

/* A second process that outlives this one. If the recorder is killed, its
 * window closed, or its thread wedged, this still stops the session, which is
 * what turned one interrupted run into a 4 GB file. */
static HANDLE g_watchdog_proc;

int ct_watchdog_main(unsigned parent_pid, int seconds, unsigned max_mb, const wchar_t *etl)
{
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    DWORD t0 = GetTickCount();
    int limit = seconds + 20;
    (void)max_mb;
    (void)etl;

    for (;;) {
        if (parent && WaitForSingleObject(parent, 500) == WAIT_OBJECT_0) break;
        if (!parent) Sleep(500);
        /* Not the file size: a trace file is larger than the events in it, and
         * this check is what ended both the 0.1.5 and the 0.1.6 run at 4.5 s. */
        if ((int)((GetTickCount() - t0) / 1000u) >= limit) break;
    }
    stop_kernel_session();
    if (parent) CloseHandle(parent);
    return 0;
}

static int start_watchdog(int seconds, unsigned max_mb, const wchar_t *etl)
{
    wchar_t exe[MAX_PATH], cmd[2048];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;

    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return -1;
    _snwprintf(cmd, 2048, L"\"%ls\" --watchdog %lu %d %u \"%ls\"",
               exe, (unsigned long)GetCurrentProcessId(), seconds, max_mb, etl);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS,
                        NULL, NULL, &si, &pi)) {
        return -1;
    }
    CloseHandle(pi.hThread);
    g_watchdog_proc = pi.hProcess;
    return 0;
}

int ct_record_idle(const wchar_t *etl, int seconds, unsigned max_mb, unsigned file_limit_mb,
                   char *err, size_t errlen)
{
    PEVENT_TRACE_PROPERTIES props;
    size_t size = 0;
    TRACEHANDLE session = 0;
    ULONG rc;
    DWORD t0;
    rec_state st;
    HANDLE wd;
    int reason;
    double secs;
    unsigned long long bytes;
    ct_stop_state fin2;
    ct_buf b;
    double fin_stall = 0.0;
    int fin_running = 1;
    int rec_status = CT_REC_OK;
    session_state last;
    int have_last = 0;
    memset(&last, 0, sizeof(last));

    if (seconds <= 0) seconds = 60;
    {
        /* The cap is a safety property, not a preference: it has a floor and a
         * hard ceiling and no way to switch it off. */
        unsigned asked = max_mb;
        if (max_mb == 0) max_mb = CT_DEFAULT_MAX_MB;
        if (max_mb < CT_MIN_MAX_MB) max_mb = CT_MIN_MAX_MB;
        if (max_mb > CT_MAX_MAX_MB) max_mb = CT_MAX_MAX_MB;
        if (asked && asked != max_mb) {
            printf("size cap: %u MB requested, using %u MB (the cap stays between %u and %u MB)\n",
                   asked, max_mb, CT_MIN_MAX_MB, CT_MAX_MAX_MB);
        }
    }
    /* One ceiling. --max-mb is the advertised limit and Windows enforces it, so
     * it holds even if this process is killed or hangs; --file-limit can only
     * lower it, never raise it. With the buffers finally the right size, a limit
     * no longer cuts a recording short: 256 MB now holds a full 60 s idle run. */
    {
        unsigned limit = max_mb;
        if (file_limit_mb && file_limit_mb < max_mb) limit = file_limit_mb;
        if (!limit) limit = CT_DEFAULT_MAX_MB;
        props = props_alloc(KERNEL_LOGGER_NAMEW, etl, limit, &size);
        file_limit_mb = limit;
    }
    if (!props) { set_err(err, errlen, "out of memory"); return -1; }

    /* Sequential mode, so the file holds every event and the size is the real
     * data. Circular mode was tried first and was wrong: a 61 s session left a
     * 256 MB file holding only the last 3 s, because the ring is bounded by the
     * buffer pool, not by the file size. Here the cap is enforced by this
     * process polling the file, and by the watchdog process if this one dies. */
    props->LogFileMode = EVENT_TRACE_FILE_MODE_SEQUENTIAL;
    props->EnableFlags = EVENT_TRACE_FLAG_PROCESS | EVENT_TRACE_FLAG_THREAD |
                         EVENT_TRACE_FLAG_CSWITCH | EVENT_TRACE_FLAG_IMAGE_LOAD |
                         EVENT_TRACE_FLAG_DPC | EVENT_TRACE_FLAG_INTERRUPT;
    /* BufferSize is in KILOBYTES, not bytes. It was set to 64 * 1024 here, which
     * asks for 64 MB per buffer; Windows caps a buffer at 16 MB, so every flush
     * wrote a nearly empty 16 MB buffer, the file filled with padding, and the
     * session ended when the file reached its limit. That is the whole story
     * behind the 4.3 s stops, the 320 MB and 3920 MB files, and the events
     * weighing a fraction of the file. 64 means 64 KB. */
    props->BufferSize = 64;
    /* More, smaller buffers, so a burst of events does not exhaust the pool. */
    props->MinimumBuffers = 64;
    props->MaximumBuffers = 256;
    props->FlushTimer = 1;

    rc = StartTraceW(&session, KERNEL_LOGGER_NAMEW, props);
    free(props);
    if (rc != ERROR_SUCCESS) {
        if (rc == ERROR_ALREADY_EXISTS) {
            set_err(err, errlen,
                    "the NT Kernel Logger is already running, so a recording was interrupted or\n"
                    "  another tool (wpr, xperf, a profiler) holds it. Run `costtrace stop`, then retry.");
        } else if (rc == ERROR_ACCESS_DENIED) {
            set_err(err, errlen, "recording needs an elevated (administrator) command prompt");
        } else {
            win_err(err, errlen, "cannot start the trace session", rc);
        }
        return -1;
    }

    printf("recording %d s of idle into %ls\n", seconds, etl);
    printf("  tracing: process, thread, context switches, image load, DPC, interrupt\n");
    printf("  size limit: %u MB, enforced by Windows\n", file_limit_mb);
    printf("  stops at %d s, or when the file reaches the %u MB limit, whichever comes first\n",
           seconds, file_limit_mb);
    printf("  press Ctrl+C to stop early\n");
    {
        session_state ss;
        if (session_query(&ss) == 0) {
            if (ss.buffer_size)
                printf("  session: flags 0x%lx, Windows reports %lu KB buffers, %lu min / %lu max, "
                       "mode 0x%lx, flush %lu s, file limit %lu MB\n",
                       (unsigned long)ss.enable_flags, (unsigned long)(ss.buffer_size / 1024),
                       (unsigned long)ss.min_buffers, (unsigned long)ss.max_buffers,
                       (unsigned long)ss.log_file_mode, (unsigned long)ss.flush_timer,
                       (unsigned long)ss.maximum_file_size);
            else
                printf("  session: flags 0x%lx, %lu min / %lu max buffers, mode 0x%lx, "
                       "flush %lu s, file limit %lu MB\n",
                       (unsigned long)ss.enable_flags, (unsigned long)ss.min_buffers,
                       (unsigned long)ss.max_buffers, (unsigned long)ss.log_file_mode,
                       (unsigned long)ss.flush_timer, (unsigned long)ss.maximum_file_size);
        }
    }
    fflush(stdout);

    memset(&st, 0, sizeof(st));
    st.seconds = seconds;
    g_rec = &st;
    /* Windows takes a moment to create the trace file and start writing, and that
     * moment is not part of the recording: a 10 s request produced a trace of
     * 8.4 s. Wait for the first buffer before starting the clock. */
    {
        DWORD wait0 = GetTickCount();
        int announced = 0;
        for (;;) {
            session_state ss;
            if (session_query(&ss) == 0 && ss.buffers_written > 0) break;
            if ((GetTickCount() - wait0) > 5000) break;
            if (!announced) {
                printf("  waiting for the session to start writing...\n");
                fflush(stdout);
                announced = 1;
            }
            Sleep(100);
        }
    }
    t0 = GetTickCount();
    wd = CreateThread(NULL, 0, watchdog_proc, &st, 0, NULL);
    start_watchdog(seconds, max_mb, etl);
    SetConsoleCtrlHandler(on_ctrl, TRUE);

    {
    DWORD last_change = GetTickCount();
    ULONG last_bw = 0;
    int stall_reported = 0;
    for (;;) {
        session_state ss;
        ct_stop_state fin;
        ct_stop d;
        memset(&fin, 0, sizeof(fin));
        fin.seconds = seconds;
        fin.cap_mb = max_mb;
        fin.file_bytes = ct_file_bytes(etl);
        fin.signalled = (InterlockedCompareExchange(&st.done, 1, 1) == 1);
        fin.watchdog = ((int)InterlockedCompareExchange(&st.reason, 0, 0) == 2);
        if (session_query(&ss) == 0) {
            last = ss;
            have_last = 1;
            /* If Windows stops handing buffers to the file, the recording is over
             * whatever the clock says. Say so when it happens, not a minute later. */
            if (ss.buffers_written != last_bw) {
                last_bw = ss.buffers_written;
                last_change = GetTickCount();
            } else if (!stall_reported && (GetTickCount() - last_change) > 5000) {
                stall_reported = 1;
                fin_stall = (double)(GetTickCount() - t0) / 1000.0;
                printf("  warning: no buffer written for %lu s (written %lu, lost %lu)\n",
                       (unsigned long)((GetTickCount() - last_change) / 1000),
                       (unsigned long)ss.buffers_written, (unsigned long)ss.log_buffers_lost);
                fflush(stdout);
            }
            fin.buffers_written = ss.buffers_written;
            fin.events_lost = ss.events_lost;
            fin.buffers_lost = ss.log_buffers_lost;
            if (ss.buffer_size >= 4096) {
                fin.have_data = 1;
                fin.buffer_size = ss.buffer_size;
                fin.data_bytes = (unsigned long long)ss.buffers_written * ss.buffer_size;
            }
        } else if (!stall_reported && (GetTickCount() - last_change) > 5000) {
            /* The session stopped answering the query, which means it has ended.
             * Before this, a session that died mid-recording looked like a quiet
             * stretch: nothing was counted, so nothing was reported. */
            stall_reported = 1;
            fin_stall = (double)(GetTickCount() - t0) / 1000.0;
            printf("  warning: the trace session has stopped answering; it ended at about %.1f s\n",
                   fin_stall);
            fflush(stdout);
        }
        d = ct_stop_decide((double)(GetTickCount() - t0) / 1000.0, &fin);
        if (d != CT_GO) {
            if (d == CT_STOP_CAP) InterlockedExchange(&st.reason, 4);
            else if (d == CT_STOP_TIME) InterlockedExchange(&st.reason, 0);
            else if (d == CT_STOP_WATCHDOG) InterlockedExchange(&st.reason, 2);
            InterlockedExchange(&st.done, 1);
            break;
        }
        Sleep(200);
    }
    }
    SetConsoleCtrlHandler(on_ctrl, FALSE);
    if (InterlockedExchange(&st.done, 1) == 0) InterlockedExchange(&st.reason, 0);
    if (wd) { WaitForSingleObject(wd, 3000); CloseHandle(wd); }

    /* stop it, then make Windows confirm that it is really gone */
    fin_running = kernel_session_running();
    stop_kernel_session();
    {
        int tries = 0;
        while (kernel_session_running() && tries < 5) {
            Sleep(200);
            stop_kernel_session();
            tries++;
        }
        if (kernel_session_running()) {
            if (g_watchdog_proc) CloseHandle(g_watchdog_proc);
            g_rec = NULL;
            set_err(err, errlen,
                    "the trace session is still running and will keep writing to the file.\n"
                    "  Stop it now with:  logman stop \"NT Kernel Logger\" -ets\n"
                    "  then delete the file and try again.");
            return -1;
        }
    }
    if (g_watchdog_proc) { TerminateProcess(g_watchdog_proc, 0); CloseHandle(g_watchdog_proc); g_watchdog_proc = NULL; }
    reason = (int)st.reason;
    g_rec = NULL;

    secs = (double)(GetTickCount() - t0) / 1000.0;
    bytes = ct_file_bytes(etl);
    memset(&fin2, 0, sizeof(fin2));
    fin2.seconds = seconds;
    fin2.cap_mb = max_mb;
    fin2.file_bytes = bytes;
    {
        DWORD hi = 0;
        DWORD lo = GetCompressedFileSizeW(etl, &hi);
        if (lo != INVALID_FILE_SIZE || hi != 0)
            fin2.allocated_bytes = ((unsigned long long)hi << 32) | lo;
    }
    fin2.signalled = (reason == 1 || reason == 3);
    fin2.watchdog = (reason == 2);
    fin2.stall_s = fin_stall;
    fin2.was_running = fin_running;
    {
        session_state hdr;
        int got = have_last ? 1 : (etl_header(etl, &hdr) == 0);
        const session_state *s = have_last ? &last : &hdr;
        if (got && s->end_time > s->start_time)
            fin2.span_s = (double)(s->end_time - s->start_time) / 1e7;
        /* The header is the only place the session's own start and end live, so
         * read it even when the query answered. */
        {
            session_state h2;
            if (etl_header(etl, &h2) == 0 && h2.end_time > h2.start_time)
                fin2.span_s = (double)(h2.end_time - h2.start_time) / 1e7;
        }
        if (got) {
            fin2.buffers_written = s->buffers_written;
            fin2.events_lost = s->events_lost;
            fin2.buffers_lost = s->log_buffers_lost;
            if (s->buffer_size >= 4096) {
                fin2.have_data = 1;
                fin2.buffer_size = s->buffer_size;
                fin2.data_bytes = (unsigned long long)s->buffers_written * s->buffer_size;
            }
        }
    }
    printf("stopped after %.1f s: %ls\n", secs, etl);
    /* Short of the time asked for, with a file limit set: that is Windows
     * refusing to extend the file, and the caller should record again without a
     * limit rather than hand this back. */
    {
        int status;
        if (reason == 1 || reason == 3) status = CT_REC_STOPPED;
        else if (reason == 4) status = CT_REC_CAPPED;
        else if (file_limit_mb &&
                 fin2.file_bytes >= (unsigned long long)file_limit_mb * 1024ULL * 1024ULL)
            status = CT_REC_CAPPED;   /* Windows ended it because the file was full */
        /* Truncation is measured from the trace itself, not from whether the
         * session was still there when the stop was asked for: the kernel logger
         * routinely reports as gone a moment before the stop lands, and a healthy
         * 60 s recording was being called INCOMPLETE because of it. A span of
         * zero means the header could not be read, which is not a truncation. */
        else if (fin2.span_s > 0.0 && fin2.span_s < (double)seconds - 2.0)
            status = CT_REC_TRUNCATED;
        else status = CT_REC_OK;
        g_last_stalled = status;
        rec_status = status;
    }
    ct_buf_init(&b);
    ct_stop_lines(&b, secs, &fin2);
    if (b.p) fputs(b.p, stdout);
    ct_buf_free(&b);
    if (rec_status == CT_REC_TRUNCATED)
        printf("  this recording is INCOMPLETE: %.1f s of the %d s asked for\n",
               fin2.span_s, seconds);
    fflush(stdout);
    return rec_status;
}

/* ------------------------------------------------------------------ */
/* wpr: boot recording                                                 */
/* ------------------------------------------------------------------ */

int ct_run_wpr(const wchar_t *args, int quiet, char *err, size_t errlen)
{
    wchar_t cmd[2048];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = 0;
    wchar_t sys[MAX_PATH];
    wchar_t wpr[MAX_PATH];
    HANDLE nul = INVALID_HANDLE_VALUE;

    GetSystemDirectoryW(sys, MAX_PATH);
    _snwprintf(wpr, MAX_PATH, L"%ls\\wpr.exe", sys);
    if (GetFileAttributesW(wpr) == INVALID_FILE_ATTRIBUTES) {
        set_err(err, errlen, "wpr.exe not found in %ls (it ships with Windows 10)", sys);
        return -1;
    }
    _snwprintf(cmd, 2048, L"\"%ls\" %ls", wpr, args);

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (quiet) {
        nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          NULL, OPEN_EXISTING, 0, NULL);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = INVALID_HANDLE_VALUE;
        si.hStdOutput = nul;
        si.hStdError = nul;
    }
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | (quiet ? DETACHED_PROCESS : 0), NULL, NULL, &si, &pi)) {
        win_err(err, errlen, "cannot run wpr.exe", GetLastError());
        return -1;
    }
    WaitForSingleObject(pi.hProcess, quiet ? 30000 : INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (code != 0) {
        set_err(err, errlen, "wpr.exe failed (exit code %lu)", (unsigned long)code);
        return -1;
    }
    return 0;
}

static const char *WPRP_TEXT =
"<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
"<WindowsPerformanceRecorder Version=\"1.0\" Author=\"CostTrace\">\n"
"  <Profiles>\n"
"    <SystemCollector Id=\"SystemCollector_CostTrace\" Name=\"CostTraceKernel\">\n"
"      <BufferSize Value=\"1024\" />\n"
"      <Buffers Value=\"256\" />\n"
"    </SystemCollector>\n"
"    <SystemProvider Id=\"SystemProvider_CostTrace\">\n"
"      <Keywords>\n"
"        <Keyword Value=\"ProcessThread\" />\n"
"        <Keyword Value=\"CSwitch\" />\n"
"        <Keyword Value=\"Loader\" />\n"
"        <Keyword Value=\"DPC\" />\n"
"        <Keyword Value=\"Interrupt\" />\n"
"      </Keywords>\n"
"    </SystemProvider>\n"
"    <Profile Id=\"CostTrace.Verbose.File\" Name=\"CostTrace\"\n"
"             Description=\"CostTrace boot trace: process, thread, context switch, image, DPC and ISR events.\"\n"
"             LoggingMode=\"File\" DetailLevel=\"Verbose\">\n"
"      <Collectors>\n"
"        <SystemCollectorId Value=\"SystemCollector_CostTrace\">\n"
"          <SystemProviderId Value=\"SystemProvider_CostTrace\" />\n"
"        </SystemCollectorId>\n"
"      </Collectors>\n"
"    </Profile>\n"
"    <Profile Id=\"CostTrace.Verbose.Memory\" Base=\"CostTrace.Verbose.File\" Name=\"CostTrace\"\n"
"             LoggingMode=\"Memory\" DetailLevel=\"Verbose\" />\n"
"  </Profiles>\n"
"</WindowsPerformanceRecorder>\n";

static int write_wprp(wchar_t *out, size_t cap, char *err, size_t errlen)
{
    wchar_t dir[MAX_PATH];
    DWORD n;
    FILE *f;
    n = GetTempPathW(MAX_PATH, dir);
    if (!n || n >= MAX_PATH) { set_err(err, errlen, "cannot find the temp folder"); return -1; }
    _snwprintf(out, cap, L"%lscosttrace.wprp", dir);
    f = _wfopen(out, L"wb");
    if (!f) { set_err(err, errlen, "cannot write %ls", out); return -1; }
    fputs(WPRP_TEXT, f);
    fclose(f);
    return 0;
}

int ct_boot_prepare(char *err, size_t errlen)
{
    wchar_t wprp[MAX_PATH];
    wchar_t args[1024];
    if (write_wprp(wprp, MAX_PATH, err, errlen) != 0) return -1;

    /* validate the profile before arming the next boot with it */
    _snwprintf(args, 1024, L"-profiledetails \"%ls!CostTrace.Verbose.File\"", wprp);
    if (ct_run_wpr(args, 0, err, errlen) != 0) {
        /* fall back to the built-in CPU profile, which also records context switches */
        _snwprintf(args, 1024, L"-boottrace -addboot CPU -filemode");
        if (ct_run_wpr(args, 0, err, errlen) != 0) return -1;
        return 1;   /* 1 = used the built-in profile */
    }
    /* File-backed, not memory. A boot trace kept only in memory fills its buffer
     * and stops recording part way through the boot: the first real boot trace
     * covered 72 s of a 106 s boot and could only account for 68% of it. With
     * -filemode the buffers are written out as they fill, so the whole boot is
     * captured, and the pool still bounds what a boot nobody stops can write. */
    _snwprintf(args, 1024, L"-boottrace -addboot \"%ls!CostTrace.Verbose.File\" -filemode", wprp);
    if (ct_run_wpr(args, 0, err, errlen) != 0) return -1;
    return 0;
}

int ct_boot_stop(const wchar_t *etl, char *err, size_t errlen)
{
    wchar_t args[2048];
    _snwprintf(args, 2048, L"-boottrace -stopboot \"%ls\" \"CostTrace boot trace\"", etl);
    return ct_run_wpr(args, 0, err, errlen);
}
