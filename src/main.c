/* main.c - the command line. This is the real tool; the GUI is a shell over
 * the same functions.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "costtrace.h"

static const char *USAGE =
"CostTrace " CT_VERSION_STR " - what Windows is actually spending its time on.\n"
"\n"
"  costtrace idle [seconds] [-o file.etl] [--top N] [--csv]\n"
"        Record N seconds (default 60) of this machine, then rank the cost.\n"
"  costtrace show <file.etl> [--top N] [--csv]\n"
"        Rank an existing trace.\n"
"  costtrace probe <file.etl>\n"
"        Say what is actually inside a trace: which event classes it holds and\n"
"        whether it has the context switches the ranking needs.\n"
"  costtrace diff <before.etl> <after.etl> [--top N] [--csv]\n"
"        Compare two traces: what got cheaper, what got worse.\n"
"  costtrace boot-prep\n"
"        Arm the next boot, then reboot. The trace is written to a file as it\n"
"        fills, so a whole boot is captured. Needs an administrator prompt.\n"
"  costtrace boot-stop <file.etl> [--top N]\n"
"        Save the boot trace after the reboot and rank it.\n"
"  costtrace clean [days]\n"
"        Delete the traces this tool recorded, older than N days (default 0, all).\n"
"        A recording reserves hundreds of megabytes, so they add up.\n"
"  costtrace stop\n"
"        Stop a trace session CostTrace left running and cancel an armed boot\n"
"        trace. Run this if a recording was interrupted.\n"
"  costtrace gui\n"
"        The same thing in a plain window. With no arguments at all, the window\n"
"        opens; any argument keeps the command line behaviour above.\n"
"\n"
"Options: --max-mb N is the size limit for a recording, in megabytes (8 to 2048,\n"
"default 256; there is no unlimited setting, and Windows enforces it, so it holds\n"
"even if this program is killed), --file-limit N can only lower that limit, --top N\n"
"sets how many\n"
"rows to show, --csv prints CSV, --force reads a trace larger than 2560 MB.\n"
"\n"
"Ranked by CPU time in milliseconds, attributed from context switches, so the\n"
"numbers add up instead of being estimated. Recording needs an administrator\n"
"prompt; reading a trace does not.\n";

static void say(const char *s) { fputs(s, stdout); fflush(stdout); }

/* Used by the automated Windows run: stop the recording from another thread the
 * same way the window does when it is closed, which is the same path Ctrl+C
 * takes. Not in the usage text on purpose. */
static DWORD WINAPI stop_after_thread(LPVOID p)
{
    Sleep((DWORD)((unsigned)(uintptr_t)p) * 1000u);
    ct_record_cancel();
    return 0;
}

static int fail(const char *err)
{
    fprintf(stderr, "costtrace: %s\n", err);
    return 1;
}

static void default_etl(wchar_t *out, size_t cap, const wchar_t *stem)
{
    wchar_t home[MAX_PATH];
    SYSTEMTIME st;
    if (!GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH)) wcscpy(home, L".");
    _snwprintf(out, cap, L"%ls\\costtrace", home);
    CreateDirectoryW(out, NULL);
    GetLocalTime(&st);
    _snwprintf(out, cap, L"%ls\\costtrace\\%ls-%04d%02d%02d-%02d%02d%02d.etl",
               home, stem, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}

static int too_big(const wchar_t *etl, int force)
{
    unsigned long long bytes = ct_file_bytes(etl);
    char path[512], msg[700];
    /* A recording is allowed to reserve up to 2048 MB, so a file this tool made
     * can be that big and must still be readable without --force. */
    if (force || bytes <= 2560ULL * 1024ULL * 1024ULL) return 0;
    WideCharToMultiByte(CP_UTF8, 0, etl, -1, path, sizeof(path), NULL, NULL);
    snprintf(msg, sizeof(msg),
             "%s is %.1f GB, which is larger than any recording this tool makes.\n"
             "  If you meant it, add --force. Otherwise delete it and record a fresh one.",
             path, (double)bytes / (1024.0 * 1024.0 * 1024.0));
    return fail(msg);
}

static int analyze_and_print(const wchar_t *etl, int topn, int csv, const char *title, int force,
                             int status, double requested)
{
    ct_result r;
    char err[512];
    ct_buf b;

    if (too_big(etl, force)) return 1;
    if (ct_analyze_etl(etl, &r, err, sizeof(err)) != 0) return fail(err);
    r.status = status;
    r.requested_sec = requested;
    ct_services_annotate(&r);
    ct_names_from_live(&r);
    ct_attribute_drivers(&r);
    ct_services_annotate_drivers(&r);

    ct_buf_init(&b);
    if (csv) ct_report_csv(&r, &b);
    else ct_report_text(&r, title, topn, &b);
    if (b.p) say(b.p);
    ct_buf_free(&b);
    ct_result_free(&r);
    /* A recording shorter than the one asked for is a failure, not a result. */
    return status == CT_REC_TRUNCATED ? 1 : 0;
}

int main(int argc, char **argv)
{
    wchar_t **wargv;
    int wargc = 0, i;
    const char *cmd;
    char cmdbuf[64];

    (void)argc; (void)argv;
    SetConsoleOutputCP(CP_UTF8);
    wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv) return 1;
    if (wargc < 2) return ct_gui_main();   /* no arguments: the window */

    WideCharToMultiByte(CP_UTF8, 0, wargv[1], -1, cmdbuf, sizeof(cmdbuf), NULL, NULL);
    cmd = cmdbuf;

    if (!strcmp(cmd, "help") || !strcmp(cmd, "-h") || !strcmp(cmd, "--help")) {
        say(USAGE);
        return 0;
    }
    if (!strcmp(cmd, "gui")) return ct_gui_main();
    if (!strcmp(cmd, "--gui-selftest")) return ct_gui_selftest();
    if (!strcmp(cmd, "--watchdog")) {
        /* internal: --watchdog <parent pid> <seconds> <max_mb> <etl> */
        if (wargc < 6) return 2;
        return ct_watchdog_main((unsigned)_wtoi(wargv[2]), _wtoi(wargv[3]),
                                (unsigned)_wtoi(wargv[4]), wargv[5]);
    }
    if (!strcmp(cmd, "clean")) {
        int days = 0;
        int n;
        if (wargc > 2) {
            char a[32];
            const char *p;
            WideCharToMultiByte(CP_UTF8, 0, wargv[2], -1, a, sizeof(a), NULL, NULL);
            for (p = a; *p; p++) {
                if (*p < '0' || *p > '9')
                    return fail("clean takes a number of days, or nothing for all of them");
            }
            days = _wtoi(wargv[2]);
        }
        n = ct_clean_traces(days);
        if (n < 0) return fail("could not look in the trace folder");
        printf("deleted %d trace file%s.\n", n, n == 1 ? "" : "s");
        return 0;
    }
    if (!strcmp(cmd, "stop")) {
        char err[512];
        int r = ct_stop_session(err, sizeof(err));
        if (r < 0) return fail(err);
        say(r ? "stopped the trace session, and cancelled any armed boot trace.\n"
              : "nothing of ours was running.\n");
        return 0;
    }

    /* options */
    {
        int topn = 15, csv = 0, seconds = 60, force = 0;
        unsigned max_mb = 0;
        unsigned file_limit_mb = 0;
        int file_limit_given = 0;
        unsigned stop_after = 0;
        const wchar_t *files[3] = {0, 0, 0};
        int nfiles = 0;
        wchar_t out[1024];

        out[0] = 0;
        for (i = 2; i < wargc; i++) {
            char a[512];
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, a, sizeof(a), NULL, NULL);
            if (!strcmp(a, "--help") || !strcmp(a, "-h") || !strcmp(a, "help")) {
                say(USAGE);
                return 0;
            } else if (!strcmp(a, "--top") && i + 1 < wargc) {
                topn = _wtoi(wargv[++i]);
                if (topn < 0) topn = 0;
                if (topn > 1000) topn = 1000;
            } else if (!strcmp(a, "--csv")) {
                csv = 1;
            } else if (!strcmp(a, "--max-mb") && i + 1 < wargc) {
                int v = _wtoi(wargv[++i]);
                max_mb = v > 0 ? (unsigned)v : 0;
            } else if (!strcmp(a, "--file-limit") && i + 1 < wargc) {
                int v = _wtoi(wargv[++i]);
                file_limit_mb = v > 0 ? (unsigned)v : 0;
                file_limit_given = 1;
            } else if (!strcmp(a, "--stop-after") && i + 1 < wargc) {
                int v = _wtoi(wargv[++i]);
                stop_after = v > 0 ? (unsigned)v : 0;
            } else if (!strcmp(a, "--force")) {
                force = 1;
            } else if ((!strcmp(a, "-o") || !strcmp(a, "--out")) && i + 1 < wargc) {
                const wchar_t *p = wargv[++i];
                if (wcslen(p) >= 1024) {
                    fprintf(stderr, "costtrace: that output path is too long\n");
                    return 2;
                }
                wcscpy(out, p);
            } else if (a[0] == '-') {
                fprintf(stderr, "costtrace: unknown option %s\n", a);
                return 2;
            } else if (nfiles < 3) {
                files[nfiles++] = wargv[i];
            }
        }

        if (!strcmp(cmd, "idle")) {
            char err[512];
            if (nfiles > 0) seconds = _wtoi(files[0]);
            if (seconds <= 0) seconds = 60;
            if (seconds > 86400) {
                printf("recording for %d s is longer than a day; using 86400 s instead\n", seconds);
                seconds = 86400;
            }
            if (!ct_is_elevated())
                return fail("recording needs an administrator prompt.\n"
                            "  Open Command Prompt as administrator and run the same command again.");
            if (!out[0]) default_etl(out, 1024, L"idle");
            (void)file_limit_given;   /* the ceiling is --max-mb; --file-limit can only lower it */
            if (stop_after) {
                HANDLE h = CreateThread(NULL, 0, stop_after_thread,
                                        (LPVOID)(uintptr_t)stop_after, 0, NULL);
                if (h) CloseHandle(h);
            }
            {
                int st = ct_record_idle(out, seconds, max_mb, file_limit_mb, err, sizeof(err));
                if (st < 0) return fail(err);
                return analyze_and_print(out, topn, csv, "idle", force, st, (double)seconds);
            }
        }

        if (!strcmp(cmd, "probe")) {
            ct_buf buf;
            char err[512];
            if (nfiles < 1) { say(USAGE); return 2; }
            ct_buf_init(&buf);
            if (ct_probe_etl(files[0], &buf, err, sizeof(err)) != 0) {
                ct_buf_free(&buf);
                return fail(err);
            }
            if (buf.p) say(buf.p);
            ct_buf_free(&buf);
            return 0;
        }

        if (!strcmp(cmd, "show")) {
            if (nfiles < 1) { say(USAGE); return 2; }
            return analyze_and_print(files[0], topn, csv, "trace", force, CT_REC_OK, 0.0);
        }

        if (!strcmp(cmd, "boot-prep")) {
            char err[512];
            int rc;
            if (!ct_is_elevated())
                return fail("arming the next boot needs an administrator prompt.");
            rc = ct_boot_prepare(err, sizeof(err));
            if (rc != 0) return fail(err);
            say("armed with the Windows CPU profile.\n");
            say("The trace is written to a file as its buffers fill, so a whole boot is\n"
                "captured. Now reboot. When you are back at the desktop, run:\n"
                "  costtrace boot-stop C:\\traces\\boot.etl\n"
                "A whole boot weighs about 1 to 2 GB. Windows sets no ceiling on a boot\n"
                "trace, so the report tells you the file size and you delete the file\n"
                "when you are done with it. If you forget the reboot, `costtrace stop`\n"
                "cancels it.\n");
            return 0;
        }

        if (!strcmp(cmd, "boot-stop")) {   /* the report below says what it covers */
            char err[512];
            if (nfiles < 1) { say(USAGE); return 2; }
            if (!ct_is_elevated())
                return fail("saving the boot trace needs an administrator prompt.");
            if (ct_boot_stop(files[0], err, sizeof(err)) != 0) return fail(err);
            return analyze_and_print(files[0], topn, csv, "boot", force, CT_REC_OK, 0.0);
        }

        if (!strcmp(cmd, "diff")) {
            ct_result a, b;
            char err[512];
            ct_buf buf;
            char la[512], lb[512];
            if (nfiles < 2) { say(USAGE); return 2; }
            if (too_big(files[0], force) || too_big(files[1], force)) return 1;
            if (ct_analyze_etl(files[0], &a, err, sizeof(err)) != 0) return fail(err);
            if (ct_analyze_etl(files[1], &b, err, sizeof(err)) != 0) {
                ct_result_free(&a);
                return fail(err);
            }
            ct_services_annotate(&a);
            ct_services_annotate(&b);
            ct_names_from_live(&a);
            ct_names_from_live(&b);
            WideCharToMultiByte(CP_UTF8, 0, files[0], -1, la, sizeof(la), NULL, NULL);
            WideCharToMultiByte(CP_UTF8, 0, files[1], -1, lb, sizeof(lb), NULL, NULL);
            ct_buf_init(&buf);
            if (csv) ct_diff_csv(&a, &b, &buf);
            else ct_diff_text(&a, &b, la, lb, topn, &buf);
            if (buf.p) say(buf.p);
            ct_buf_free(&buf);
            ct_result_free(&a);
            ct_result_free(&b);
            return 0;
        }
    }

    fprintf(stderr, "costtrace: unknown command '%s'\n\n", cmd);
    say(USAGE);
    return 2;
}
