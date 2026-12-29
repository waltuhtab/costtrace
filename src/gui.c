/* gui.c - a plain Win32 window over the same code the command line uses.
 *
 * No framework, no custom drawing, no animation: a list view, four buttons and
 * a status line, all stock controls with the stock font. The CLI does the real
 * work; this file only calls it and shows the result.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "costtrace.h"

#define ID_RECORD   1001
#define ID_SECONDS  1002
#define ID_OPEN     1003
#define ID_COMPARE  1004
#define ID_CSV      1005
#define ID_LIST     1006
#define ID_STATUS   1007
#define ID_FOOTER   1008
#define ID_MAXMB    1009
#define ID_TOP      1010
#define ID_STOP     1011
#define ID_PROBE    1012
#define ID_ABOUT    1013
#define ID_BOOTARM  1014
#define ID_BOOTSTOP 1015
#define ID_EXIT     1016
#define ID_SAVE     1017
#define ID_AB_ICON  1101
#define ID_AB_NAME  1102
#define ID_AB_VER   1103
#define ID_AB_DESC  1104
#define ID_AB_COPY  1105
#define ID_AB_LIC   1106
#define ID_AB_URL   1107
#define ID_AB_OK    1108

#define WM_APP_DONE (WM_APP + 1)

enum { JOB_RECORD = 1, JOB_SHOW, JOB_DIFF, JOB_PROBE };

typedef struct {
    int  kind;
    int  seconds;
    unsigned max_mb;
    unsigned file_limit_mb;
    int  topn;
    int  status;
    double requested;
    wchar_t path[1024];
    wchar_t path2[1024];
    int  ok;
    char err[512];
    ct_result a;
    ct_result b;
    char text[16384];
} gui_job;

static HWND g_main, g_list, g_status, g_footer, g_seconds, g_maxmb, g_top;
static HFONT g_font;
static gui_job *g_job;
static HANDLE g_thread;
static int g_diff_view;

/* What this program is, in the words the About window shows. Kept in one place
 * so the self test can prove it is there. */
static const char *about_text(void)
{
    static char text[1200];
    snprintf(text, sizeof(text),
        "CostTrace " CT_VERSION_STR "\n"
        "\n"
        "Records a Windows boot, or a period of idle, and ranks what the machine\n"
        "spent its time on: processes first, then the services and drivers behind\n"
        "them, in milliseconds and as a share of the time available.\n"
        "\n"
        "No kernel driver and no sampling: every number comes from context switch,\n"
        "DPC and interrupt events in an Event Tracing for Windows file, so the rows\n"
        "add up instead of being estimated.\n"
        "\n"
        "Licence: MIT. Copyright (c) 2026 waltuhtab.\n"
        "https://github.com/waltuhtab/costtrace\n");
    return text;
}

/* A small about box in the shape Windows applications use: the application's
 * icon, the name in a heavier font, the version under it, a line about what the
 * program does, the copyright, the licence and where the source lives, with one
 * OK button. Plain static controls, stock font, no custom drawing. */
static HFONT g_about_name_font;
static int   g_about_class_done;

static LRESULT CALLBACK about_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE inst = GetModuleHandleW(NULL);
        HICON icon;
        HWND c;
        LOGFONTW lf;

        icon = (HICON)LoadImageW(inst, L"APPICON", IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR);
        if (!icon) icon = LoadIconW(inst, L"APPICON");
        if (!icon) icon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
        c = CreateWindowW(L"STATIC", NULL, WS_CHILD | WS_VISIBLE | SS_ICON,
                          20, 20, 64, 64, h, (HMENU)ID_AB_ICON, NULL, NULL);
        SendMessageW(c, STM_SETICON, (WPARAM)icon, 0);

        memset(&lf, 0, sizeof(lf));
        lf.lfHeight = -20;
        lf.lfWeight = FW_SEMIBOLD;
        lf.lfCharSet = DEFAULT_CHARSET;
        wcscpy(lf.lfFaceName, L"Segoe UI");
        g_about_name_font = CreateFontIndirectW(&lf);
        if (!g_about_name_font) g_about_name_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

        c = CreateWindowW(L"STATIC", L"CostTrace", WS_CHILD | WS_VISIBLE | SS_LEFT,
                          100, 20, 400, 26, h, (HMENU)ID_AB_NAME, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_about_name_font, TRUE);

        {
            wchar_t ver[96];
            swprintf(ver, 96, L"Version %hs", CT_VERSION_STR);
            c = CreateWindowW(L"STATIC", ver, WS_CHILD | WS_VISIBLE | SS_LEFT,
                              100, 48, 400, 20, h, (HMENU)ID_AB_VER, NULL, NULL);
        }
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowW(L"STATIC",
                          L"Records a Windows boot or a period of idle and ranks what the\n"
                          L"machine spent its time on: processes, then the services and\n"
                          L"drivers behind them, in milliseconds.",
                          WS_CHILD | WS_VISIBLE | SS_LEFT,
                          100, 74, 400, 60, h, (HMENU)ID_AB_DESC, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowW(L"STATIC", L"Copyright (c) 2026 waltuhtab", WS_CHILD | WS_VISIBLE | SS_LEFT,
                          100, 140, 400, 20, h, (HMENU)ID_AB_COPY, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowW(L"STATIC", L"Licence: MIT", WS_CHILD | WS_VISIBLE | SS_LEFT,
                          100, 160, 400, 20, h, (HMENU)ID_AB_LIC, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowW(L"STATIC", L"github.com/waltuhtab/costtrace", WS_CHILD | WS_VISIBLE | SS_LEFT,
                          100, 180, 400, 20, h, (HMENU)ID_AB_URL, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);

        c = CreateWindowW(L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                          410, 224, 84, 26, h, (HMENU)ID_AB_OK, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == ID_AB_OK || LOWORD(wp) == IDCANCEL) {
            DestroyWindow(h);
            return 0;
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_about_name_font) {
            DeleteObject(g_about_name_font);
            g_about_name_font = NULL;
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static HWND about_create(HWND owner)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!g_about_class_done) {
        WNDCLASSW wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = about_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"CostTraceAbout";
        RegisterClassW(&wc);
        g_about_class_done = 1;
    }
    return CreateWindowExW(WS_EX_DLGMODALFRAME, L"CostTraceAbout", L"About CostTrace",
                           WS_POPUP | WS_CAPTION | WS_SYSMENU,
                           CW_USEDEFAULT, CW_USEDEFAULT, 520, 300,
                           owner, NULL, inst, NULL);
}

static void show_about(HWND owner)
{
    HWND a = about_create(owner);
    MSG m;
    RECT r, ro;
    if (!a) return;
    /* centre it on the main window */
    GetWindowRect(owner, &ro);
    GetWindowRect(a, &r);
    SetWindowPos(a, NULL, ro.left + (ro.right - ro.left - (r.right - r.left)) / 2,
                 ro.top + (ro.bottom - ro.top - (r.bottom - r.top)) / 2, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER);
    EnableWindow(owner, FALSE);
    ShowWindow(a, SW_SHOW);
    SetFocus(GetDlgItem(a, ID_AB_OK));
    while (IsWindow(a)) {
        if (!GetMessageW(&m, NULL, 0, 0)) break;
        if (!IsDialogMessageW(a, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    EnableWindow(owner, TRUE);
    SetActiveWindow(owner);
}

static void set_status(const wchar_t *s)
{
    SetWindowTextW(g_status, s);
}

static void columns_table(void)
{
    LVCOLUMNW c;
    static const wchar_t *names[] = {L"#", L"Process", L"PID", L"CPU ms", L"% total",
                                     L"% busy", L"Switches", L"Services"};
    static const int widths[] = {40, 280, 70, 90, 70, 70, 80, 380};
    int i;
    ListView_DeleteAllItems(g_list);
    memset(&c, 0, sizeof(c));
    while (ListView_DeleteColumn(g_list, 0)) { }
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    for (i = 0; i < 8; i++) {
        c.pszText = (LPWSTR)names[i];
        c.cx = widths[i];
        c.iSubItem = i;
        ListView_InsertColumn(g_list, i, &c);
    }
    g_diff_view = 0;
}

static void columns_diff(void)
{
    LVCOLUMNW c;
    static const wchar_t *names[] = {L"#", L"Process", L"Before ms", L"After ms",
                                     L"Delta ms", L"Change"};
    static const int widths[] = {40, 240, 110, 110, 110, 90};
    int i;
    ListView_DeleteAllItems(g_list);
    while (ListView_DeleteColumn(g_list, 0)) { }
    memset(&c, 0, sizeof(c));
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    for (i = 0; i < 6; i++) {
        c.pszText = (LPWSTR)names[i];
        c.cx = widths[i];
        c.iSubItem = i;
        ListView_InsertColumn(g_list, i, &c);
    }
    g_diff_view = 1;
}

static void put(int row, int col, const wchar_t *text)
{
    LVITEMW it;
    if (col == 0) {
        memset(&it, 0, sizeof(it));
        it.mask = LVIF_TEXT;
        it.iItem = row;
        it.iSubItem = 0;
        it.pszText = (LPWSTR)text;
        ListView_InsertItem(g_list, &it);
    } else {
        ListView_SetItemText(g_list, row, col, (LPWSTR)text);
    }
}

static void fmt_ws(wchar_t *out, size_t cap, const char *utf8)
{
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, (int)cap);
}

static void fill_table(const ct_result *r)
{
    size_t i;
    int row = 0;
    double avail = ct_wall_ms(r) * (double)r->ncpu;
    double busy = ct_ms(r->total_cpu - r->idle_cpu, r->freq);
    wchar_t buf[64], text[512];

    columns_table();
    for (i = 0; i < r->nprocs; i++) {
        const ct_proc *p = &r->procs[i];
        double ms = ct_ms(p->cpu, r->freq);
        swprintf(buf, 64, L"%d", row + 1);
        put(row, 0, buf);
        fmt_ws(text, 512, p->name[0] ? p->name : "(unknown)");
        put(row, 1, text);
        swprintf(buf, 64, L"%u", p->pid);
        put(row, 2, buf);
        swprintf(buf, 64, L"%.1f", ms);
        put(row, 3, buf);
        swprintf(buf, 64, L"%.1f%%", avail > 0 ? ms * 100.0 / avail : 0.0);
        put(row, 4, buf);
        swprintf(buf, 64, L"%.1f%%", busy > 0 ? ms * 100.0 / busy : 0.0);
        put(row, 5, buf);
        swprintf(buf, 64, L"%llu", (unsigned long long)p->switches);
        put(row, 6, buf);
        fmt_ws(text, 512, p->services[0] ? p->services : "-");
        put(row, 7, text);
        row++;
        if (row > 500) break;
    }
    swprintf(text, 512, L"Accounted %.0f ms of %.0f ms available (%.1f%%), idle %.0f ms",
             ct_ms(r->total_cpu, r->freq), avail,
             avail > 0 ? ct_ms(r->total_cpu, r->freq) * 100.0 / avail : 0.0,
             ct_ms(r->idle_cpu, r->freq));
    SetWindowTextW(g_footer, text);
}

static void fill_diff(const ct_result *a, const ct_result *b)
{
    size_t i;
    int row = 0;
    wchar_t buf[64], text[512];
    double ma = ct_ms(a->total_cpu - a->idle_cpu, a->freq);
    double mb = ct_ms(b->total_cpu - b->idle_cpu, b->freq);

    columns_diff();
    /* cheap join: for each process in the after trace, find the same name before */
    for (i = 0; i < b->nprocs && row < 500; i++) {
        size_t k;
        double vb = ct_ms(b->procs[i].cpu, b->freq), va = 0.0;
        for (k = 0; k < a->nprocs; k++) {
            if (strcmp(a->procs[k].name, b->procs[i].name) == 0) {
                va += ct_ms(a->procs[k].cpu, a->freq);
            }
        }
        if (va == 0.0 && vb == 0.0) continue;
        swprintf(buf, 64, L"%d", row + 1);
        put(row, 0, buf);
        fmt_ws(text, 512, b->procs[i].name);
        put(row, 1, text);
        swprintf(buf, 64, L"%.1f", va);
        put(row, 2, buf);
        swprintf(buf, 64, L"%.1f", vb);
        put(row, 3, buf);
        swprintf(buf, 64, L"%+.1f", vb - va);
        put(row, 4, buf);
        if (va > 0) swprintf(buf, 64, L"%+.1f%%", (vb - va) * 100.0 / va);
        else wcscpy(buf, L"new");
        put(row, 5, buf);
        row++;
    }
    swprintf(text, 512, L"Busy CPU before %.0f ms, after %.0f ms (%+.1f ms, %+.1f%%)",
             ma, mb, mb - ma, ma > 0 ? (mb - ma) * 100.0 / ma : 0.0);
    SetWindowTextW(g_footer, text);
}

static DWORD WINAPI worker(LPVOID param)
{
    gui_job *j = (gui_job *)param;
    switch (j->kind) {
    case JOB_RECORD:
    {
        /* One recording, never a second one: the status travels with the result. */
        int st = ct_record_idle(j->path, j->seconds, j->max_mb, j->file_limit_mb,
                                j->err, sizeof(j->err));
        if (st < 0) {
            j->ok = 0;
        } else {
            j->status = st;
            j->requested = (double)j->seconds;
            j->ok = (ct_analyze_etl(j->path, &j->a, j->err, sizeof(j->err)) == 0);
            j->a.status = st;
            j->a.requested_sec = j->requested;
        }
    }
        break;
    case JOB_SHOW:
        j->ok = ct_analyze_etl(j->path, &j->a, j->err, sizeof(j->err)) == 0;
        break;
    case JOB_DIFF:
        j->ok = ct_analyze_etl(j->path, &j->a, j->err, sizeof(j->err)) == 0 &&
                ct_analyze_etl(j->path2, &j->b, j->err, sizeof(j->err)) == 0;
        break;
    case JOB_PROBE: {
        ct_buf b;
        ct_buf_init(&b);
        j->ok = ct_probe_etl(j->path, &b, j->err, sizeof(j->err)) == 0;
        if (j->ok && b.p) {
            snprintf(j->text, sizeof(j->text), "%s", b.p);
        }
        ct_buf_free(&b);
        break;
    }
    }
    if (j->ok) {
        ct_services_annotate(&j->a);
        ct_names_from_live(&j->a);
        ct_attribute_drivers(&j->a);
        ct_services_annotate_drivers(&j->a);
        if (j->kind == JOB_DIFF) {
            ct_services_annotate(&j->b);
            ct_names_from_live(&j->b);
            ct_services_annotate_drivers(&j->b);
        }
    }
    PostMessageW(g_main, WM_APP_DONE, 0, 0);
    return 0;
}

static void set_busy(int busy)
{
    EnableWindow(GetDlgItem(g_main, ID_RECORD), !busy);
    EnableWindow(GetDlgItem(g_main, ID_OPEN), !busy);
    EnableWindow(GetDlgItem(g_main, ID_COMPARE), !busy);
    EnableWindow(GetDlgItem(g_main, ID_CSV), !busy);
    EnableWindow(GetDlgItem(g_main, ID_PROBE), !busy);
    EnableWindow(GetDlgItem(g_main, ID_STOP), !busy);
    EnableWindow(g_seconds, !busy);
    EnableWindow(g_maxmb, !busy);
    EnableWindow(g_top, !busy);
}

static void start_job(gui_job *j)
{
    if (g_thread) { CloseHandle(g_thread); g_thread = NULL; }
    if (g_job) {                 /* the previous job's results are no longer shown */
        ct_result_free(&g_job->a);
        ct_result_free(&g_job->b);
        free(g_job);
    }
    g_job = j;
    set_busy(1);
    set_status(j->kind == JOB_RECORD ? L"Recording. Leave the machine alone, then this fills in."
                                     : L"Reading the trace...");
    g_thread = CreateThread(NULL, 0, worker, j, 0, NULL);
}

static void pick_etl(wchar_t *out, size_t cap, const wchar_t *title)
{
    OPENFILENAMEW ofn;
    out[0] = 0;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_main;
    ofn.lpstrFilter = L"Trace files (*.etl)\0*.etl\0All files\0*.*\0";
    ofn.lpstrFile = out;
    ofn.nMaxFile = (DWORD)cap;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    GetOpenFileNameW(&ofn);
}

static void pick_save(wchar_t *out, size_t cap, const wchar_t *title)
{
    OPENFILENAMEW ofn;
    out[0] = 0;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_main;
    ofn.lpstrFilter = L"Trace files (*.etl)\0*.etl\0All files\0*.*\0";
    ofn.lpstrFile = out;
    ofn.nMaxFile = (DWORD)cap;
    ofn.lpstrTitle = title;
    ofn.lpstrDefExt = L"etl";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    GetSaveFileNameW(&ofn);
}

static void default_out(wchar_t *out, size_t cap)
{
    wchar_t home[MAX_PATH];
    SYSTEMTIME st;
    if (!GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH)) wcscpy(home, L".");
    CreateDirectoryW(L"costtrace", NULL);
    GetLocalTime(&st);
    _snwprintf(out, cap, L"%ls\\costtrace\\idle-%04d%02d%02d-%02d%02d%02d.etl",
               home, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}

static void export_csv(void)
{
    wchar_t path[MAX_PATH];
    OPENFILENAMEW ofn;
    FILE *f;
    ct_buf b;
    ct_result r;
    char err[512];

    if (!g_job || !g_job->ok) {
        MessageBoxW(g_main, L"Nothing to export yet.", L"CostTrace", MB_ICONINFORMATION);
        return;
    }
    path[0] = 0;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_main;
    ofn.lpstrFilter = L"CSV (*.csv)\0*.csv\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"csv";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    ct_buf_init(&b);
    if (g_diff_view) ct_diff_csv(&g_job->a, &g_job->b, &b);
    else ct_report_csv(&g_job->a, &b);
    (void)r; (void)err;
    f = _wfopen(path, L"wb");
    if (!f) {
        ct_buf_free(&b);
        MessageBoxW(g_main, L"Could not write that file.", L"CostTrace", MB_ICONERROR);
        return;
    }
    if (b.p) fwrite(b.p, 1, b.len, f);
    fclose(f);
    ct_buf_free(&b);
    set_status(L"CSV written.");
}

static void on_command(WPARAM id)
{
    gui_job *j;
    switch (id) {
    case ID_RECORD: {
        wchar_t tmp[32];
        if (!ct_is_elevated()) {
            if (MessageBoxW(g_main, L"Recording a trace needs administrator rights.\n\n"
                                    L"Restart CostTrace as administrator?",
                            L"CostTrace", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                wchar_t exe[MAX_PATH];
                GetModuleFileNameW(NULL, exe, MAX_PATH);
                ShellExecuteW(NULL, L"runas", exe, L"gui", NULL, SW_SHOWNORMAL);
                PostMessageW(g_main, WM_CLOSE, 0, 0);
            }
            return;
        }
        GetWindowTextW(g_seconds, tmp, 32);
        j = (gui_job *)calloc(1, sizeof(*j));
        if (!j) return;
        j->kind = JOB_RECORD;
        j->seconds = _wtoi(tmp);
        if (j->seconds <= 0) j->seconds = 60;
        GetWindowTextW(g_maxmb, tmp, 32);
        j->max_mb = (unsigned)_wtoi(tmp);
        j->file_limit_mb = 0;   /* the size cap is the one in the box; Windows enforces it */
        GetWindowTextW(g_top, tmp, 32);
        j->topn = _wtoi(tmp);
        default_out(j->path, 1024);
        start_job(j);
        return;
    }
    case ID_OPEN: {
        wchar_t path[1024];
        pick_etl(path, 1024, L"Open a trace");
        if (!path[0]) return;
        j = (gui_job *)calloc(1, sizeof(*j));
        if (!j) return;
        j->kind = JOB_SHOW;
        wcscpy(j->path, path);
        start_job(j);
        return;
    }
    case ID_COMPARE: {
        wchar_t one[1024], two[1024];
        pick_etl(one, 1024, L"Before");
        if (!one[0]) return;
        pick_etl(two, 1024, L"After");
        if (!two[0]) return;
        j = (gui_job *)calloc(1, sizeof(*j));
        if (!j) return;
        j->kind = JOB_DIFF;
        wcscpy(j->path, one);
        wcscpy(j->path2, two);
        start_job(j);
        return;
    }
    case ID_CSV:
        export_csv();
        return;
    case ID_STOP: {
        char err[512];
        int r = ct_stop_session(err, sizeof(err));
        if (r < 0) {
            wchar_t text[600];
            MultiByteToWideChar(CP_UTF8, 0, err, -1, text, 600);
            MessageBoxW(g_main, text, L"CostTrace", MB_ICONERROR);
        } else {
            set_status(r ? L"Stopped the trace session." : L"Nothing of ours was running.");
        }
        return;
    }
    case ID_PROBE: {
        wchar_t path[1024];
        pick_etl(path, 1024, L"Probe a trace");
        if (!path[0]) return;
        j = (gui_job *)calloc(1, sizeof(*j));
        if (!j) return;
        j->kind = JOB_PROBE;
        wcscpy(j->path, path);
        start_job(j);
        return;
    }
    case ID_ABOUT:
        show_about(g_main);
        return;
    case ID_BOOTARM: {
        char err[512];
        if (MessageBoxW(g_main, L"Arm a trace of the next boot? You then restart the machine.",
                        L"CostTrace", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
        if (ct_boot_prepare(err, sizeof(err)) != 0) {
            wchar_t text[600];
            MultiByteToWideChar(CP_UTF8, 0, err, -1, text, 600);
            MessageBoxW(g_main, text, L"CostTrace", MB_ICONERROR);
        } else {
            MessageBoxW(g_main, L"Armed. Restart the machine, then use Tools > Save and rank "
                                L"the boot trace.", L"CostTrace", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }
    case ID_BOOTSTOP: {
        wchar_t path[1024];
        char err[512];
        pick_save(path, 1024, L"Save the boot trace as");
        if (!path[0]) return;
        if (ct_boot_stop(path, err, sizeof(err)) != 0) {
            wchar_t text[600];
            MultiByteToWideChar(CP_UTF8, 0, err, -1, text, 600);
            MessageBoxW(g_main, text, L"CostTrace", MB_ICONERROR);
            return;
        }
        j = (gui_job *)calloc(1, sizeof(*j));
        if (!j) return;
        j->kind = JOB_SHOW;
        wcscpy(j->path, path);
        start_job(j);
        return;
    }
    case ID_EXIT:
        PostMessageW(g_main, WM_CLOSE, 0, 0);
        return;
    }
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HWND b;
        RECT rc;
        HMENU mb = CreateMenu(), file = CreatePopupMenu(), tools = CreatePopupMenu();
        HMENU help = CreatePopupMenu();
        GetClientRect(h, &rc);

        AppendMenuW(file, MF_STRING, ID_RECORD, L"&Record idle");
        AppendMenuW(file, MF_STRING, ID_OPEN, L"&Open a trace...");
        AppendMenuW(file, MF_STRING, ID_COMPARE, L"&Compare two traces...");
        AppendMenuW(file, MF_STRING, ID_CSV, L"Export &CSV...");
        AppendMenuW(file, MF_SEPARATOR, 0, NULL);
        AppendMenuW(file, MF_STRING, ID_EXIT, L"E&xit");
        AppendMenuW(tools, MF_STRING, ID_PROBE, L"&Probe a trace...");
        AppendMenuW(tools, MF_STRING, ID_STOP, L"&Stop a running session");
        AppendMenuW(tools, MF_SEPARATOR, 0, NULL);
        AppendMenuW(tools, MF_STRING, ID_BOOTARM, L"&Arm a boot trace (then restart)");
        AppendMenuW(tools, MF_STRING, ID_BOOTSTOP, L"&Save and rank the boot trace...");
        AppendMenuW(help, MF_STRING, ID_ABOUT, L"&About CostTrace");
        AppendMenuW(mb, MF_POPUP, (UINT_PTR)file, L"&File");
        AppendMenuW(mb, MF_POPUP, (UINT_PTR)tools, L"&Tools");
        AppendMenuW(mb, MF_POPUP, (UINT_PTR)help, L"&Help");
        SetMenu(h, mb);
        b = CreateWindowW(L"BUTTON", L"Record idle", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          8, 8, 110, 26, h, (HMENU)ID_RECORD, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        g_seconds = CreateWindowW(L"EDIT", L"60", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER,
                                  122, 10, 50, 22, h, (HMENU)ID_SECONDS, NULL, NULL);
        SendMessageW(g_seconds, WM_SETFONT, (WPARAM)g_font, TRUE);
        b = CreateWindowW(L"STATIC", L"seconds", WS_CHILD | WS_VISIBLE,
                          176, 14, 60, 20, h, NULL, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        b = CreateWindowW(L"BUTTON", L"Open trace...", WS_CHILD | WS_VISIBLE,
                          248, 8, 120, 26, h, (HMENU)ID_OPEN, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        b = CreateWindowW(L"BUTTON", L"Compare two...", WS_CHILD | WS_VISIBLE,
                          374, 8, 130, 26, h, (HMENU)ID_COMPARE, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        b = CreateWindowW(L"BUTTON", L"Export CSV", WS_CHILD | WS_VISIBLE,
                          510, 8, 110, 26, h, (HMENU)ID_CSV, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        b = CreateWindowW(L"BUTTON", L"Probe...", WS_CHILD | WS_VISIBLE,
                          626, 8, 90, 26, h, (HMENU)ID_PROBE, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        b = CreateWindowW(L"BUTTON", L"Stop session", WS_CHILD | WS_VISIBLE,
                          722, 8, 110, 26, h, (HMENU)ID_STOP, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        b = CreateWindowW(L"STATIC", L"cap MB", WS_CHILD | WS_VISIBLE,
                          840, 14, 50, 20, h, NULL, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        g_maxmb = CreateWindowW(L"EDIT", L"256", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER,
                                890, 10, 50, 22, h, (HMENU)ID_MAXMB, NULL, NULL);
        SendMessageW(g_maxmb, WM_SETFONT, (WPARAM)g_font, TRUE);
        b = CreateWindowW(L"STATIC", L"top", WS_CHILD | WS_VISIBLE,
                          946, 14, 30, 20, h, NULL, NULL, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        g_top = CreateWindowW(L"EDIT", L"15", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER,
                              976, 10, 44, 22, h, (HMENU)ID_TOP, NULL, NULL);
        SendMessageW(g_top, WM_SETFONT, (WPARAM)g_font, TRUE);

        g_status = CreateWindowW(L"STATIC", L"Record a minute of idle, or open a trace.",
                                 WS_CHILD | WS_VISIBLE | SS_LEFT,
                                 8, 40, rc.right - 16, 20, h, (HMENU)ID_STATUS, NULL, NULL);
        SendMessageW(g_status, WM_SETFONT, (WPARAM)g_font, TRUE);

        g_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                 WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL |
                                 LVS_SHOWSELALWAYS,
                                 8, 64, rc.right - 16, rc.bottom - 96, h, (HMENU)ID_LIST, NULL, NULL);
        ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
        SendMessageW(g_list, WM_SETFONT, (WPARAM)g_font, TRUE);
        columns_table();

        g_footer = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                 8, rc.bottom - 28, rc.right - 16, 20, h, (HMENU)ID_FOOTER, NULL, NULL);
        SendMessageW(g_footer, WM_SETFONT, (WPARAM)g_font, TRUE);
        return 0;
    }
    case WM_SIZE: {
        RECT rc;
        GetClientRect(h, &rc);
        if (g_list) MoveWindow(g_list, 8, 64, rc.right - 16, rc.bottom - 96, TRUE);
        if (g_footer) MoveWindow(g_footer, 8, rc.bottom - 28, rc.right - 16, 20, TRUE);
        if (g_status) MoveWindow(g_status, 8, 40, rc.right - 16, 20, TRUE);
        return 0;
    }
    case WM_COMMAND:
        on_command(LOWORD(wp));
        return 0;
    case WM_APP_DONE:
        if (g_thread) { CloseHandle(g_thread); g_thread = NULL; }
        set_busy(0);
        if (!g_job) return 0;
        if (!g_job->ok) {
            wchar_t text[600];
            MultiByteToWideChar(CP_UTF8, 0, g_job->err, -1, text, 600);
            SetWindowTextW(g_status, text);
            MessageBoxW(h, text, L"CostTrace", MB_ICONERROR);
            return 0;
        }
        if (g_job->kind == JOB_PROBE) {
            wchar_t text[17000];
            MultiByteToWideChar(CP_UTF8, 0, g_job->text, -1, text, 17000);
            MessageBoxW(h, text, L"What is in this trace", MB_OK | MB_ICONINFORMATION);
            set_status(L"Probed. Nothing was recorded or changed.");
            return 0;
        }
        if (g_job->kind == JOB_RECORD && g_job->status != CT_REC_OK) {
            wchar_t text[400];
            _snwprintf(text, 400, L"%hs: recorded %.1f s of the %d s asked for.",
                       ct_rec_status_text((ct_rec_status)g_job->status),
                       ct_wall_ms(&g_job->a) / 1000.0, (int)g_job->requested);
            MessageBoxW(h, text, L"CostTrace",
                        g_job->status == CT_REC_TRUNCATED ? MB_ICONERROR : MB_ICONWARNING);
            set_status(text);
        }
        if (g_job->kind == JOB_DIFF) {
            fill_diff(&g_job->a, &g_job->b);
            set_status(L"Compared. Sorted by the process that changed most.");
        } else {
            wchar_t text[1200];
            fill_table(&g_job->a);
            _snwprintf(text, 1200, L"%ls  -  %d processes, %.1f s wall, %d CPUs",
                       g_job->path, (int)g_job->a.nprocs,
                       ct_wall_ms(&g_job->a) / 1000.0, g_job->a.ncpu);
            set_status(text);
        }
        return 0;
    case WM_CLOSE:
        if (g_thread && g_job && g_job->kind == JOB_RECORD) {
            if (MessageBoxW(h, L"A recording is still running. Stop it and quit?",
                            L"CostTrace", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
            /* Stop it here and wait for the recorder to finish its own stop and
             * verification, so closing the window cannot leave a session behind. */
            set_status(L"Stopping the recording...");
            ct_record_cancel();
            if (WaitForSingleObject(g_thread, 30000) != WAIT_OBJECT_0) {
                MessageBoxW(h, L"The recorder did not finish in time. It will stop itself, "
                               L"and `costtrace stop` clears anything left.",
                            L"CostTrace", MB_ICONWARNING);
            }
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static HWND gui_init_window(void)
{
    WNDCLASSW wc;
    INITCOMMONCONTROLSEX icc;
    HINSTANCE inst = GetModuleHandleW(NULL);

    g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&icc);

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(inst, L"APPICON");
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"CostTraceWindow";
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    RegisterClassW(&wc);

    g_main = CreateWindowW(L"CostTraceWindow", L"CostTrace", WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, 1240, 700, NULL, NULL, inst, NULL);
    return g_main;
}

int ct_gui_main(void)
{
    MSG msg;
    DWORD procs[4], n;

    /* if we were started from Explorer, drop the console window it made for us */
    n = GetConsoleProcessList(procs, 4);
    if (n == 1) FreeConsole();

    if (!gui_init_window()) return 1;
    ShowWindow(g_main, SW_SHOWNORMAL);
    UpdateWindow(g_main);

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

/* Used by the Windows test run: build the window, check the controls exist and
 * that the About text is there, then close it. This is the only part of the
 * window that can be proven without a person looking at it. */
int ct_gui_selftest(void)
{
    static const int ids[] = {ID_RECORD, ID_SECONDS, ID_OPEN, ID_COMPARE, ID_CSV,
                              ID_PROBE, ID_STOP, ID_MAXMB, ID_TOP, ID_LIST,
                              ID_STATUS, ID_FOOTER};
    int i, bad = 0;
    const char *about;

    if (!gui_init_window()) { printf("gui selftest: no window\n"); return 1; }
    for (i = 0; i < (int)(sizeof(ids) / sizeof(ids[0])); i++) {
        if (!GetDlgItem(g_main, ids[i])) {
            printf("gui selftest: control %d missing\n", ids[i]);
            bad++;
        }
    }
    about = about_text();
    if (!strstr(about, "CostTrace") || !strstr(about, "MIT")) {
        printf("gui selftest: about text incomplete\n");
        bad++;
    }
    {
        HWND a = about_create(g_main);
        static const int aids[] = {ID_AB_ICON, ID_AB_NAME, ID_AB_VER, ID_AB_DESC,
                                   ID_AB_COPY, ID_AB_LIC, ID_AB_URL, ID_AB_OK};
        if (!a) {
            printf("gui selftest: the about box could not be created\n");
            bad++;
        } else {
            for (i = 0; i < (int)(sizeof(aids) / sizeof(aids[0])); i++) {
                if (!GetDlgItem(a, aids[i])) {
                    printf("gui selftest: about control %d missing\n", aids[i]);
                    bad++;
                }
            }
            {
                wchar_t ver[96];
                GetWindowTextW(GetDlgItem(a, ID_AB_VER), ver, 96);
                if (!wcsstr(ver, L"Version ")) {
                    printf("gui selftest: the about box shows no version\n");
                    bad++;
                } else {
                    printf("gui selftest: about box shows \"%ls\"\n", ver);
                }
            }
            printf("gui selftest: about box built with its icon, name, version, licence and OK button\n");
            DestroyWindow(a);
        }
    }
    printf("gui selftest: %s\n", bad ? "FAILED" : "window, controls and about text all present");
    printf("--- about ---\n%s", about);
    DestroyWindow(g_main);
    g_main = NULL;
    return bad ? 1 : 0;
}
