import sys

def rep(path, old, new):
    s = open(path).read()
    if s.count(old) != 1:
        print("FAIL", path, repr(old[:70]), s.count(old)); sys.exit(1)
    open(path, 'w').write(s.replace(old, new)); print("ok", path)

# --- stop state gains the stall and the "was it already dead" facts ---
rep('src/costtrace.h',
'''    double   span_s;         /* how much of it the trace itself covers */''',
'''    double   span_s;         /* how much of it the trace itself covers */
    double   stall_s;        /* when the session stopped writing, 0 if never */
    int      was_running;    /* the session was still alive when the stop was asked */''')

rep('src/core.c',
'''    if (s->span_s > 0.0) {''',
'''    if (s->stall_s > 0.0)
        ct_buf_addf(out, "  the session stopped writing at %.1f s: nothing reached the file after that\\n",
                    s->stall_s);
    if (!s->was_running)
        ct_buf_addf(out, "  the session had already ended on its own before the stop was asked for\\n");
    if (s->span_s > 0.0) {''')

# --- the file limit becomes an explicit choice, so it can be tested ---
rep('src/costtrace.h',
'''int  ct_record_idle(const wchar_t *etl, int seconds, unsigned max_mb, char *err, size_t errlen);''',
'''int  ct_record_idle(const wchar_t *etl, int seconds, unsigned max_mb, unsigned file_limit_mb,
                    char *err, size_t errlen);''')

rep('src/etw.c',
'''int ct_record_idle(const wchar_t *etl, int seconds, unsigned max_mb, char *err, size_t errlen)''',
'''int ct_record_idle(const wchar_t *etl, int seconds, unsigned max_mb, unsigned file_limit_mb,
                   char *err, size_t errlen)''')

rep('src/etw.c',
'''static PEVENT_TRACE_PROPERTIES props_alloc(const wchar_t *name, const wchar_t *file,
                                           unsigned max_mb, size_t *out_size)''',
'''static PEVENT_TRACE_PROPERTIES props_alloc(const wchar_t *name, const wchar_t *file,
                                           unsigned file_limit_mb, size_t *out_size)''')

rep('src/etw.c',
'''    /* The ceiling belongs to Windows: in sequential mode the session stops when
     * the file reaches MaximumFileSize, and that holds even if this process dies.
     * Left at zero, Windows picked 368 MB for a 10 s recording of 4 MB of events,
     * so the file was always going to be larger than the cap the user asked for. */
    p->MaximumFileSize = max_mb;
    (void)max_mb;''',
'''    /* A file limit of zero leaves the size to Windows, which reserves a file of
     * its own choosing (320 to 368 MB on the machines seen so far). A limit makes
     * the file exactly that size. Either way the file is a reservation, not the
     * data, and in sequential mode Windows may stop writing when it thinks the
     * file is full, so this is a switch the caller sets on purpose. */
    p->MaximumFileSize = file_limit_mb;''')

rep('src/etw.c',
'''    props = props_alloc(KERNEL_LOGGER_NAMEW, etl, max_mb, &size);''',
'''    props = props_alloc(KERNEL_LOGGER_NAMEW, etl, file_limit_mb, &size);''')

# --- stall detection in the wait loop ---
rep('src/etw.c',
'''    for (;;) {
        session_state ss;
        ct_stop_state fin;
        ct_stop d;
        memset(&fin, 0, sizeof(fin));''',
'''    {
    DWORD last_change = GetTickCount();
    ULONG last_bw = 0;
    double stalled_at = 0.0;
    int stall_reported = 0;
    for (;;) {
        session_state ss;
        ct_stop_state fin;
        ct_stop d;
        memset(&fin, 0, sizeof(fin));''')

rep('src/etw.c',
'''        if (session_query(&ss) == 0) {
            last = ss;
            have_last = 1;
            fin.buffers_written = ss.buffers_written;''',
'''        if (session_query(&ss) == 0) {
            last = ss;
            have_last = 1;
            /* If Windows stops handing buffers to the file, the recording is over
             * whatever the clock says. Say so when it happens, not a minute later. */
            if (ss.buffers_written != last_bw) {
                last_bw = ss.buffers_written;
                last_change = GetTickCount();
            } else if (!stall_reported && (GetTickCount() - last_change) > 5000) {
                stalled_at = (double)(GetTickCount() - t0) / 1000.0;
                stall_reported = 1;
                printf("  warning: no buffer written for %lu s (written %lu, lost %lu)\\n",
                       (unsigned long)((GetTickCount() - last_change) / 1000),
                       (unsigned long)ss.buffers_written, (unsigned long)ss.log_buffers_lost);
                fflush(stdout);
            }
            fin.buffers_written = ss.buffers_written;''')

rep('src/etw.c',
'''        Sleep(200);
    }
    SetConsoleCtrlHandler(on_ctrl, FALSE);''',
'''        Sleep(200);
    }
    fin_stall = stalled_at;
    }
    SetConsoleCtrlHandler(on_ctrl, FALSE);''')

# declarations
rep('src/etw.c',
'''    ct_stop_state fin2;
    ct_buf b;''',
'''    ct_stop_state fin2;
    ct_buf b;
    double fin_stall = 0.0;''')

# --- remember whether the session was alive when we asked it to stop ---
rep('src/etw.c',
'''    /* stop it, then make Windows confirm that it is really gone */
    stop_kernel_session();''',
'''    /* stop it, then make Windows confirm that it is really gone */
    fin_running = kernel_session_running();
    stop_kernel_session();''')

rep('src/etw.c',
'''    double fin_stall = 0.0;''',
'''    double fin_stall = 0.0;
    int fin_running = 1;''')

rep('src/etw.c',
'''    fin2.signalled = (reason == 1 || reason == 3);
    fin2.watchdog = (reason == 2);''',
'''    fin2.signalled = (reason == 1 || reason == 3);
    fin2.watchdog = (reason == 2);
    fin2.stall_s = fin_stall;
    fin2.was_running = fin_running;''')

# --- the session line should show the file limit that was actually set ---
rep('src/etw.c',
'''    printf("  tracing: process, thread, context switches, image load, DPC, interrupt\\n");''',
'''    printf("  tracing: process, thread, context switches, image load, DPC, interrupt\\n");
    printf("  file limit: %s\\n", file_limit_mb ? "set" : "left to Windows (0 = no limit requested)");''')
