/* services.c - put service names next to process ids and driver modules.
 *
 * A service is not a process: many services share one svchost.exe, so the
 * honest answer for those rows is the list of services living in that process.
 * Drivers are matched from the .sys name in the trace to the service that
 * points at the same file.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsvc.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "costtrace.h"

typedef struct {
    DWORD pid;
    char  names[CT_MAX_SERVICES];
    int   count;
} svc_pid_row;

static svc_pid_row *g_pid_rows;
static size_t g_pid_n;
static int g_loaded;

static void lower(char *s)
{
    for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
}

static void base_name_plain(const char *path, char *out, size_t cap)
{
    const char *p = path, *q;
    for (q = path; *q; q++) if (*q == '\\' || *q == '/') p = q + 1;
    snprintf(out, cap, "%s", p);
}

static void base_name_lower(const char *path, char *out, size_t cap)
{
    const char *p = path, *q;
    for (q = path; *q; q++) if (*q == '\\' || *q == '/') p = q + 1;
    snprintf(out, cap, "%s", p);
    lower(out);
}

static void append_name(char *dst, size_t cap, const char *name)
{
    size_t l = strlen(dst), n = strlen(name);
    if (l + n + 2 >= cap) return;
    if (l) { dst[l++] = ','; }
    memcpy(dst + l, name, n + 1);
}

static void load_services(void)
{
    SC_HANDLE scm;
    DWORD needed = 0, count = 0, resume = 0, i;
    LPENUM_SERVICE_STATUS_PROCESSW buf = NULL;

    if (g_loaded) return;
    g_loaded = 1;

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return;

    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
                          NULL, 0, &needed, &count, &resume, NULL);
    if (needed == 0) { CloseServiceHandle(scm); return; }
    buf = (LPENUM_SERVICE_STATUS_PROCESSW)malloc(needed);
    if (!buf) { CloseServiceHandle(scm); return; }
    resume = 0;
    if (!EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
                               (LPBYTE)buf, needed, &needed, &count, &resume, NULL)) {
        free(buf);
        CloseServiceHandle(scm);
        return;
    }

    g_pid_rows = (svc_pid_row *)calloc(count ? count : 1, sizeof(svc_pid_row));
    if (g_pid_rows) {
        for (i = 0; i < count; i++) {
            DWORD pid = buf[i].ServiceStatusProcess.dwProcessId;
            size_t k;
            char narrow[128];
            if (pid == 0) continue;
            WideCharToMultiByte(CP_UTF8, 0, buf[i].lpServiceName, -1, narrow, sizeof(narrow), NULL, NULL);
            for (k = 0; k < g_pid_n; k++) if (g_pid_rows[k].pid == pid) break;
            if (k == g_pid_n) {
                if (g_pid_n >= count) break;
                g_pid_rows[g_pid_n].pid = pid;
                g_pid_n++;
            }
            append_name(g_pid_rows[k].names, sizeof(g_pid_rows[k].names), narrow);
            g_pid_rows[k].count++;
        }
    }
    free(buf);
    CloseServiceHandle(scm);
}

void ct_services_annotate(ct_result *r)
{
    size_t i, k;
    load_services();
    for (i = 0; i < r->nprocs; i++) {
        ct_proc *p = &r->procs[i];
        for (k = 0; k < g_pid_n; k++) {
            if (g_pid_rows[k].pid != p->pid) continue;
            if (g_pid_rows[k].count > 1) {
                snprintf(p->services, sizeof(p->services), "%s (+%d in this process)",
                         g_pid_rows[k].names, g_pid_rows[k].count - 1);
            } else {
                snprintf(p->services, sizeof(p->services), "%s", g_pid_rows[k].names);
            }
            break;
        }
    }
}

/* Look up the service that owns a driver image file. Slow-ish (one query per
 * driver), so it is only asked about modules that actually appear in the table. */
static const char *service_for_driver(const char *module)
{
    SC_HANDLE scm;
    DWORD needed = 0, count = 0, resume = 0, i;
    LPENUM_SERVICE_STATUSW buf = NULL;
    char want[96];
    static char found[96];

    base_name_lower(module, want, sizeof(want));
    found[0] = 0;

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return NULL;
    EnumServicesStatusW(scm, SERVICE_DRIVER, SERVICE_ACTIVE, NULL, 0, &needed, &count, &resume);
    if (needed) {
        buf = (LPENUM_SERVICE_STATUSW)malloc(needed);
        if (buf && EnumServicesStatusW(scm, SERVICE_DRIVER, SERVICE_ACTIVE, buf, needed,
                                       &needed, &count, &resume)) {
            for (i = 0; i < count && !found[0]; i++) {
                SC_HANDLE svc;
                LPQUERY_SERVICE_CONFIGW cfg;
                DWORD cfg_size = 0;
                char narrow[256];
                svc = OpenServiceW(scm, buf[i].lpServiceName, SERVICE_QUERY_CONFIG);
                if (!svc) continue;
                QueryServiceConfigW(svc, NULL, 0, &cfg_size);
                cfg = (LPQUERY_SERVICE_CONFIGW)malloc(cfg_size ? cfg_size : 1);
                if (cfg && QueryServiceConfigW(svc, cfg, cfg_size, &cfg_size)) {
                    char file[96];
                    WideCharToMultiByte(CP_UTF8, 0, cfg->lpBinaryPathName ? cfg->lpBinaryPathName : L"",
                                        -1, narrow, sizeof(narrow), NULL, NULL);
                    base_name_lower(narrow, file, sizeof(file));
                    if (strcmp(file, want) == 0) {
                        WideCharToMultiByte(CP_UTF8, 0, buf[i].lpServiceName, -1,
                                            found, sizeof(found), NULL, NULL);
                    }
                }
                free(cfg);
                CloseServiceHandle(svc);
            }
        }
        free(buf);
    }
    CloseServiceHandle(scm);
    return found[0] ? found : NULL;
}

/* Processes already running when the trace started have no start event, so the
 * trace carries no name for them. Ask the live system: this runs on the machine
 * that recorded, so a pid that is still alive is the same process. */
void ct_names_from_live(ct_result *r)
{
    size_t i;
    for (i = 0; i < r->nprocs; i++) {
        ct_proc *p = &r->procs[i];
        HANDLE h;
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (p->name[0]) continue;
        h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p->pid);
        if (!h) continue;
        if (QueryFullProcessImageNameW(h, 0, path, &n)) {
            char full[600], name[CT_MAX_NAME];
            WideCharToMultiByte(CP_UTF8, 0, path, -1, full, sizeof(full), NULL, NULL);
            base_name_plain(full, name, sizeof(name));
            snprintf(p->name, sizeof(p->name), "%s", name);
        }
        CloseHandle(h);
    }
}

/* Every loaded kernel module, with the extent a routine address has to fall in.
 * EnumDeviceDrivers gives the base addresses and names but not the sizes, so the
 * size is taken as the distance to the next module, which is what a sorted base
 * list gives you for non-overlapping modules. */
int ct_drivers_from_live(ct_module **out, size_t *out_n)
{
    DWORD needed = 0, count = 0, i, j;
    LPVOID *bases = NULL;
    ct_module *mods = NULL;

    *out = NULL;
    *out_n = 0;
    /* The sizing call always fails with ERROR_INSUFFICIENT_BUFFER and fills in
     * `needed`; its FALSE return is the documented way to ask for the size, not
     * a failure. Treating it as one made this return before it ever ran. */
    EnumDeviceDrivers(NULL, 0, &needed);
    if (needed == 0) return -1;
    bases = (LPVOID *)malloc(needed);
    if (!bases) return -1;
    if (!EnumDeviceDrivers(bases, needed, &needed)) { free(bases); return -1; }
    count = needed / (DWORD)sizeof(LPVOID);
    mods = (ct_module *)calloc(count ? count : 1, sizeof(ct_module));
    if (!mods) { free(bases); return -1; }

    /* sort by base address, insertion sort is fine for a few hundred modules */
    for (i = 1; i < count; i++) {
        LPVOID key = bases[i];
        for (j = i; j > 0 && (uintptr_t)bases[j - 1] > (uintptr_t)key; j--) bases[j] = bases[j - 1];
        bases[j] = key;
    }
    for (i = 0; i < count; i++) {
        wchar_t wname[MAX_PATH];
        char name[CT_MAX_NAME];
        DWORD len = GetDeviceDriverBaseNameW(bases[i], wname, MAX_PATH);
        if (len == 0) continue;
        WideCharToMultiByte(CP_UTF8, 0, wname, -1, name, sizeof(name), NULL, NULL);
        snprintf(mods[i].name, sizeof(mods[i].name), "%s", name);
        mods[i].base = (uint64_t)(uintptr_t)bases[i];
        mods[i].size = (i + 1 < count) ? (uint64_t)((uintptr_t)bases[i + 1] - (uintptr_t)bases[i])
                                       : 32ULL * 1024ULL * 1024ULL;
    }
    free(bases);
    *out = mods;
    *out_n = count;
    return 0;
}

void ct_attribute_drivers(ct_result *r)
{
    ct_module *mods = NULL;
    size_t n = 0;
    if (!r) return;
    if (r->naddrs == 0 && r->nmods > 0) return;      /* the trace already had images */
    if (ct_drivers_from_live(&mods, &n) != 0 || n == 0) return;
    ct_resolve_addresses(r, mods, n);
    free(mods);
}

void ct_services_annotate_drivers(ct_result *r)
{
    size_t i;
    for (i = 0; i < r->nmods; i++) {
        const char *name;
        if (r->mods[i].dpc == 0 && r->mods[i].isr == 0) continue;
        name = service_for_driver(r->mods[i].name);
        if (name) snprintf(r->mods[i].service, sizeof(r->mods[i].service), "%s", name);
    }
}

/* ------------------------------------------------------------------ */
/* cleaning up                                                         */
/* ------------------------------------------------------------------ */

int ct_clean_traces(int days)
{
    wchar_t dir[MAX_PATH], pat[MAX_PATH], home[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    FILETIME now;
    ULARGE_INTEGER now64;
    int deleted = 0;

    if (!GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH)) return -1;
    _snwprintf(dir, MAX_PATH, L"%ls\\costtrace", home);
    _snwprintf(pat, MAX_PATH, L"%ls\\costtrace\\*.etl", home);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    GetSystemTimeAsFileTime(&now);
    now64.LowPart = now.dwLowDateTime;
    now64.HighPart = now.dwHighDateTime;
    do {
        ULARGE_INTEGER w;
        unsigned long long age_days;
        wchar_t full[MAX_PATH];
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        w.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        w.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        if (w.QuadPart > now64.QuadPart) continue;
        age_days = (now64.QuadPart - w.QuadPart) / (10000000ULL * 60ULL * 60ULL * 24ULL);
        if (days > 0 && age_days < (unsigned long long)days) continue;
        _snwprintf(full, MAX_PATH, L"%ls\\costtrace\\%ls", home, fd.cFileName);
        if (DeleteFileW(full)) deleted++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return deleted;
}
