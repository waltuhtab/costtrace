import sys

def rep(path, old, new):
    s = open(path).read()
    if s.count(old) != 1:
        print("FAIL", path, repr(old[:70]), s.count(old)); sys.exit(1)
    open(path, 'w').write(s.replace(old, new)); print("ok", path)

# ---- an internal switch that stops the recording from inside, the same way the
#      window does when it closes, so the automated run can prove that path ----
rep('src/main.c',
'''static int fail(const char *msg)''',
'''/* Used by the automated Windows run: stop the recording from another thread the
 * same way the window does when it is closed, which is the same path Ctrl+C
 * takes. Not in the usage text on purpose. */
static DWORD WINAPI stop_after_thread(LPVOID p)
{
    Sleep((DWORD)((unsigned)(uintptr_t)p) * 1000u);
    ct_record_cancel();
    return 0;
}

static int fail(const char *msg)''')

rep('src/main.c',
'''        unsigned file_limit_mb = 0;
        int file_limit_given = 0;''',
'''        unsigned file_limit_mb = 0;
        int file_limit_given = 0;
        unsigned stop_after = 0;''')

rep('src/main.c',
'''            } else if (!strcmp(a, "--force")) {''',
'''            } else if (!strcmp(a, "--stop-after") && i + 1 < wargc) {
                int v = _wtoi(wargv[++i]);
                stop_after = v > 0 ? (unsigned)v : 0;
            } else if (!strcmp(a, "--force")) {''')

rep('src/main.c',
'''            {
                int st = ct_record_idle(out, seconds, max_mb, file_limit_mb, err, sizeof(err));''',
'''            if (stop_after) {
                HANDLE h = CreateThread(NULL, 0, stop_after_thread,
                                        (LPVOID)(uintptr_t)stop_after, 0, NULL);
                if (h) CloseHandle(h);
            }
            {
                int st = ct_record_idle(out, seconds, max_mb, file_limit_mb, err, sizeof(err));''')
