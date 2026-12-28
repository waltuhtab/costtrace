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

#define WM_APP_DONE (WM_APP + 1)

enum { JOB_RECORD = 1, JOB_SHOW, JOB_DIFF };

typedef struct {
    int  kind;
    int  seconds;
    wchar_t path[1024];
    wchar_t path2[1024];
    int  ok;
    char err[512];
    ct_result a;
    ct_result b;
} gui_job;

static HWND g_main, g_list, g_status, g_footer, g_seconds;
static HFONT g_font;
static gui_job *g_job;
static HANDLE g_thread;
static int g_diff_view;

static void set_status(const wchar_t *s)
{
    SetWindowTextW(g_status, s);
}

static void columns_table(void)
{
    LVCOLUMNW c;
    static const wchar_t *names[] = {L"#", L"Process", L"PID", L"CPU ms", L"% total",
                                     L"% busy", L"Switches", L"Services"};
    static const int widths[] = {40, 200, 60, 90, 70, 70, 80, 380};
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
        j->ok = (ct_record_idle(j->path, j->seconds, 0, 0, j->err, sizeof(j->err)) == 0) &&
                (ct_analyze_etl(j->path, &j->a, j->err, sizeof(j->err)) == 0);
        break;
    case JOB_SHOW:
        j->ok = ct_analyze_etl(j->path, &j->a, j->err, sizeof(j->err)) == 0;
        break;
    case JOB_DIFF:
        j->ok = ct_analyze_etl(j->path, &j->a, j->err, sizeof(j->err)) == 0 &&
                ct_analyze_etl(j->path2, &j->b, j->err, sizeof(j->err)) == 0;
        break;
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
    EnableWindow(g_seconds, !busy);
}

static void start_job(gui_job *j)
{
    if (g_thread) { CloseHandle(g_thread); g_thread = NULL; }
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
    }
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HWND b;
        RECT rc;
        GetClientRect(h, &rc);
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
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int ct_gui_main(void)
{
    WNDCLASSW wc;
    MSG msg;
    INITCOMMONCONTROLSEX icc;
    HINSTANCE inst = GetModuleHandleW(NULL);
    DWORD procs[4], n;

    /* if we were started from Explorer, drop the console window it made for us */
    n = GetConsoleProcessList(procs, 4);
    if (n == 1) FreeConsole();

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
                           CW_USEDEFAULT, CW_USEDEFAULT, 980, 620, NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    ShowWindow(g_main, SW_SHOWNORMAL);
    UpdateWindow(g_main);

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
