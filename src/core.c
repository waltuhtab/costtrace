/* core.c - the attribution engine and the report text.
 *
 * Portable C11: no Windows headers, no OS calls. The Windows layer decodes ETW
 * into ct_event and feeds it here, which is what makes the arithmetic testable
 * on any machine.
 *
 * Attribution method
 * ------------------
 * A context switch event names the thread that just stopped running and the
 * thread that just started, and carries a timestamp. So for every switch-in we
 * remember when that thread started running; on its next switch-out the
 * difference is CPU time that thread really used. Summing per thread and
 * grouping by process gives CPU time per process, with no sampling and no
 * estimation.
 *
 * Idle is tracked per processor: a switch-in to thread 0 means that processor
 * went idle, and the next switch-in on that processor closes the idle span.
 * Because the spans tile the timeline, the sum of (process CPU + idle) must
 * come out at the wall time times the number of processors. That identity is
 * printed as the accounting check, so a mis-parsed trace shows up as a number
 * that does not add up instead of as a plausible table.
 */
#include "costtrace.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t tid;
    uint32_t pid;
    int64_t  in_ts;
    uint8_t  has_in;
    uint8_t  used;
} ct_thread_slot;

struct ct_engine {
    int     ncpu;
    int64_t freq;

    ct_thread_slot *th;
    size_t th_cap, th_n;

    ct_proc *procs;
    size_t p_n, p_cap;

    uint32_t *pidx;         /* pid -> index+1, 0 = empty */
    size_t pidx_cap;

    ct_module *mods;
    size_t m_n, m_cap;

    ct_addr *addrs;             /* DPC/ISR routines, by address */
    size_t a_n, a_cap;
    uint32_t *aidx;
    size_t aidx_cap;

    int64_t *idle_start;    /* per processor, -1 when running */

    int64_t t_first, t_last;
    int     have_t;

    uint64_t ev_total, ev_cswitch, ev_dpc, ev_isr, ev_proc, ev_thread, ev_image;
    uint64_t switches_unattributed;
    uint64_t dpc_suspect;
    int      have_cswitch;

    int64_t idle_cpu;
    int64_t dpc_total, isr_total;
};

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

double ct_ms(int64_t ticks, int64_t freq)
{
    if (freq <= 0) return 0.0;
    return (double)ticks * 1000.0 / (double)freq;
}

double ct_wall_ms(const ct_result *r)
{
    if (!r || r->freq <= 0) return 0.0;
    return (double)(r->t_last - r->t_first) * 1000.0 / (double)r->freq;
}

/* How much of the machine's time the trace accounts for, as a fraction: the
 * same figure the report prints, in a form the diff header can show. */
double ct_accounted_pct(const ct_result *r)
{
    double avail;
    if (!r) return 0.0;
    avail = ct_wall_ms(r) * (double)r->ncpu;
    return avail > 0.0 ? ct_ms(r->total_cpu, r->freq) / avail : 0.0;
}

/* The report calls 97% to 103% a pass; a diff header says the same thing. */
int ct_accounted_ok(double pct)
{
    return pct >= 0.97 && pct <= 1.03;
}

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    return q;
}

static uint64_t hash64(uint64_t v)
{
    v ^= v >> 33; v *= 0xff51afd7ed558ccdULL;
    v ^= v >> 33; v *= 0xc4ceb9fe1a85ec53ULL;
    v ^= v >> 33;
    return v;
}

static uint64_t hash32(uint32_t v)
{
    v ^= v >> 16; v *= 0x7feb352dU;
    v ^= v >> 15; v *= 0x846ca68bU;
    v ^= v >> 16;
    return (uint64_t)v;
}

static void copy_name(char *dst, size_t cap, const char *src)
{
    size_t i;
    if (!src) { dst[0] = 0; return; }
    for (i = 0; i + 1 < cap && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

/* ------------------------------------------------------------------ */
/* thread table                                                        */
/* ------------------------------------------------------------------ */

static void th_grow(ct_engine *e)
{
    size_t ncap = e->th_cap ? e->th_cap * 2 : 4096;
    ct_thread_slot *nt = (ct_thread_slot *)calloc(ncap, sizeof(*nt));
    size_t i;
    if (!nt) return;
    for (i = 0; i < e->th_cap; i++) {
        if (!e->th[i].used) continue;
        size_t j = (size_t)(hash32(e->th[i].tid) & (ncap - 1));
        while (nt[j].used) j = (j + 1) & (ncap - 1);
        nt[j] = e->th[i];
    }
    free(e->th);
    e->th = nt;
    e->th_cap = ncap;
}

static ct_thread_slot *th_slot(ct_engine *e, uint32_t tid, int create)
{
    size_t j;
    if (tid == CT_TID_UNKNOWN) return NULL;
    if (e->th_cap == 0 || e->th_n * 10 >= e->th_cap * 7) {
        th_grow(e);
        if (e->th_cap == 0) return NULL;
    }
    j = (size_t)(hash32(tid) & (e->th_cap - 1));
    for (;;) {
        if (!e->th[j].used) {
            if (!create) return NULL;
            e->th[j].used = 1;
            e->th[j].tid = tid;
            e->th[j].pid = CT_PID_UNKNOWN;
            e->th[j].in_ts = 0;
            e->th[j].has_in = 0;
            e->th_n++;
            return &e->th[j];
        }
        if (e->th[j].tid == tid) return &e->th[j];
        j = (j + 1) & (e->th_cap - 1);
    }
}

/* ------------------------------------------------------------------ */
/* process table                                                       */
/* ------------------------------------------------------------------ */

static void pidx_grow(ct_engine *e)
{
    size_t ncap = e->pidx_cap ? e->pidx_cap * 2 : 1024;
    uint32_t *np = (uint32_t *)calloc(ncap, sizeof(*np));
    size_t i;
    if (!np) return;
    for (i = 0; i < e->pidx_cap; i++) {
        uint32_t idxp1 = e->pidx[i];
        if (!idxp1) continue;
        {
            uint32_t pid = e->procs[idxp1 - 1].pid;
            size_t j = (size_t)(hash32(pid) & (ncap - 1));
            while (np[j]) j = (j + 1) & (ncap - 1);
            np[j] = idxp1;
        }
    }
    free(e->pidx);
    e->pidx = np;
    e->pidx_cap = ncap;
}

static ct_proc *proc_get(ct_engine *e, uint32_t pid)
{
    size_t j;
    if (e->pidx_cap == 0 || e->p_n * 10 >= e->pidx_cap * 7) {
        pidx_grow(e);
        if (e->pidx_cap == 0) return NULL;
    }
    j = (size_t)(hash32(pid) & (e->pidx_cap - 1));
    for (;;) {
        if (!e->pidx[j]) break;
        if (e->procs[e->pidx[j] - 1].pid == pid) return &e->procs[e->pidx[j] - 1];
        j = (j + 1) & (e->pidx_cap - 1);
    }
    if (e->p_n == e->p_cap) {
        size_t ncap = e->p_cap ? e->p_cap * 2 : 256;
        ct_proc *np = (ct_proc *)xrealloc(e->procs, ncap * sizeof(*np));
        if (!np) return NULL;
        e->procs = np;
        e->p_cap = ncap;
    }
    {
        ct_proc *p = &e->procs[e->p_n];
        memset(p, 0, sizeof(*p));
        p->pid = pid;
        p->first_ts = -1;
        p->last_ts = -1;
        if (pid == 0) {
            p->is_idle = 1;
            copy_name(p->name, sizeof(p->name), "Idle");
        } else if (pid == 4) {
            /* always running before any trace starts, so it never has a start event */
            copy_name(p->name, sizeof(p->name), "System");
        }
        e->pidx[j] = (uint32_t)(e->p_n + 1);
        e->p_n++;
        return p;
    }
}

/* ------------------------------------------------------------------ */
/* module (kernel image) table                                         */
/* ------------------------------------------------------------------ */

static void mod_add(ct_engine *e, const char *name, uint64_t base, uint64_t size)
{
    ct_module *m;
    if (e->m_n == e->m_cap) {
        size_t ncap = e->m_cap ? e->m_cap * 2 : 256;
        ct_module *nm = (ct_module *)xrealloc(e->mods, ncap * sizeof(*nm));
        if (!nm) return;
        e->mods = nm;
        e->m_cap = ncap;
    }
    m = &e->mods[e->m_n++];
    memset(m, 0, sizeof(*m));
    copy_name(m->name, sizeof(m->name), name ? name : "?");
    m->base = base;
    m->size = size;
}

static ct_module *mod_by_addr(ct_engine *e, uint64_t addr)
{
    size_t i;
    for (i = 0; i < e->m_n; i++) {
        ct_module *m = &e->mods[i];
        if (addr >= m->base && addr < m->base + m->size) return m;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* address table (DPC/ISR routines)                                    */
/* ------------------------------------------------------------------ */

static void aidx_grow(ct_engine *e)
{
    size_t ncap = e->aidx_cap ? e->aidx_cap * 2 : 512;
    uint32_t *np = (uint32_t *)calloc(ncap, sizeof(*np));
    size_t i;
    if (!np) return;
    for (i = 0; i < e->aidx_cap; i++) {
        uint32_t idxp1 = e->aidx[i];
        if (!idxp1) continue;
        {
            size_t j = (size_t)(hash64(e->addrs[idxp1 - 1].addr) & (ncap - 1));
            while (np[j]) j = (j + 1) & (ncap - 1);
            np[j] = idxp1;
        }
    }
    free(e->aidx);
    e->aidx = np;
    e->aidx_cap = ncap;
}

static ct_addr *addr_get(ct_engine *e, uint64_t addr)
{
    size_t j;
    if (e->aidx_cap == 0 || e->a_n * 10 >= e->aidx_cap * 7) {
        aidx_grow(e);
        if (e->aidx_cap == 0) return NULL;
    }
    j = (size_t)(hash64(addr) & (e->aidx_cap - 1));
    for (;;) {
        if (!e->aidx[j]) break;
        if (e->addrs[e->aidx[j] - 1].addr == addr) return &e->addrs[e->aidx[j] - 1];
        j = (j + 1) & (e->aidx_cap - 1);
    }
    if (e->a_n == e->a_cap) {
        size_t ncap = e->a_cap ? e->a_cap * 2 : 256;
        ct_addr *np = (ct_addr *)xrealloc(e->addrs, ncap * sizeof(*np));
        if (!np) return NULL;
        e->addrs = np;
        e->a_cap = ncap;
    }
    memset(&e->addrs[e->a_n], 0, sizeof(ct_addr));
    e->addrs[e->a_n].addr = addr;
    e->aidx[j] = (uint32_t)(e->a_n + 1);
    return &e->addrs[e->a_n++];
}

/* ------------------------------------------------------------------ */
/* engine                                                             */
/* ------------------------------------------------------------------ */

ct_engine *ct_engine_new(int ncpu, int64_t freq)
{
    ct_engine *e = (ct_engine *)calloc(1, sizeof(*e));
    int i;
    if (!e) return NULL;
    e->ncpu = ncpu > 0 ? ncpu : 1;
    e->freq = freq > 0 ? freq : 10000000LL;
    e->idle_start = (int64_t *)xrealloc(NULL, sizeof(int64_t) * (size_t)e->ncpu);
    if (!e->idle_start) { free(e); return NULL; }
    for (i = 0; i < e->ncpu; i++) e->idle_start[i] = -1;
    return e;
}

void ct_engine_free(ct_engine *e)
{
    if (!e) return;
    free(e->th);
    free(e->procs);
    free(e->pidx);
    free(e->mods);
    free(e->addrs);
    free(e->aidx);
    free(e->idle_start);
    free(e);
}

int64_t ct_engine_span(const ct_engine *e)
{
    if (!e || !e->have_t) return 0;
    return e->t_last - e->t_first;
}

void ct_engine_set_freq(ct_engine *e, int64_t freq)
{
    if (e && freq > 0) e->freq = freq;
}

int ct_calibrate_freq(int64_t span_ticks, double wall_seconds, int64_t *freq)
{
    double implied, ratio;
    int64_t nf;
    if (!freq || *freq <= 0 || span_ticks <= 0 || wall_seconds <= 0.05) return 0;
    implied = (double)span_ticks / (double)*freq;
    ratio = implied / wall_seconds;
    /* within a factor of two is the normal slack between the session window and
     * the events actually seen; outside it means a different clock */
    if (ratio >= 0.5 && ratio <= 2.0) return 0;
    nf = (int64_t)((double)span_ticks / wall_seconds);
    if (nf <= 0) return 0;
    *freq = nf;
    return 1;
}

static void note_proc_name(ct_engine *e, uint32_t pid, const char *name)
{
    ct_proc *p;
    if (!name || !name[0]) return;
    p = proc_get(e, pid);
    if (!p) return;
    if (p->name[0] == 0 || p->is_idle == 0) {
        /* keep the first real name we get; process start events arrive first */
        if (p->name[0] == 0) copy_name(p->name, sizeof(p->name), name);
    }
}

void ct_engine_feed(ct_engine *e, const ct_event *ev)
{
    if (!e || !ev) return;
    e->ev_total++;

    if (!e->have_t) { e->t_first = e->t_last = ev->ts; e->have_t = 1; }
    else {
        if (ev->ts < e->t_first) e->t_first = ev->ts;
        if (ev->ts > e->t_last) e->t_last = ev->ts;
    }

    switch (ev->kind) {

    case CT_EV_CSWITCH: {
        uint32_t ntid = (ev->new_tid != CT_TID_UNKNOWN) ? ev->new_tid : ev->tid;
        int cpu = (int)ev->cpu;

        e->ev_cswitch++;
        e->have_cswitch = 1;

        /* the thread that just stopped running gets the time since it started */
        if (ev->old_tid != CT_TID_UNKNOWN && ev->old_tid != 0) {
            ct_thread_slot *s = th_slot(e, ev->old_tid, 0);
            if (s && s->has_in) {
                int64_t d = ev->ts - s->in_ts;
                if (d > 0 && s->pid != CT_PID_UNKNOWN) {
                    ct_proc *p = proc_get(e, s->pid);
                    if (p) {
                        p->cpu += d;
                        if (p->last_ts < ev->ts) p->last_ts = ev->ts;
                        if (p->first_ts < 0) p->first_ts = s->in_ts;
                    }
                } else if (d > 0) {
                    e->switches_unattributed++;
                }
                s->has_in = 0;
            } else {
                e->switches_unattributed++;
            }
        }

        /* the thread that just started running */
        if (ntid == 0) {
            /* processor went idle */
            if (cpu >= 0 && cpu < e->ncpu && e->idle_start[cpu] < 0)
                e->idle_start[cpu] = ev->ts;
        } else {
            if (cpu >= 0 && cpu < e->ncpu && e->idle_start[cpu] >= 0) {
                int64_t d = ev->ts - e->idle_start[cpu];
                if (d > 0) e->idle_cpu += d;
                e->idle_start[cpu] = -1;
            }
            {
                ct_thread_slot *s = th_slot(e, ntid, 1);
                if (s) {
                    if (ev->pid != CT_PID_UNKNOWN) s->pid = ev->pid;
                    s->in_ts = ev->ts;
                    s->has_in = 1;
                    if (s->pid != CT_PID_UNKNOWN) {
                        ct_proc *p = proc_get(e, s->pid);
                        if (p) {
                            p->switches++;
                            if (p->first_ts < 0) p->first_ts = ev->ts;
                        }
                    }
                }
            }
        }
        break;
    }

    case CT_EV_THREAD_START:
    case CT_EV_THREAD_RUNDOWN: {
        ct_thread_slot *s;
        e->ev_thread++;
        if (ev->tid == CT_TID_UNKNOWN) break;
        s = th_slot(e, ev->tid, 1);
        if (!s) break;
        if (ev->kind == CT_EV_THREAD_START) {
            /* a new thread with a recycled id: forget the old span */
            s->has_in = 0;
            if (ev->pid != CT_PID_UNKNOWN) {
                ct_proc *p = proc_get(e, ev->pid);
                if (p) p->threads++;
            }
        }
        if (ev->pid != CT_PID_UNKNOWN) s->pid = ev->pid;
        break;
    }

    case CT_EV_PROCESS_START:
    case CT_EV_PROCESS_RUNDOWN:
    case CT_EV_PROCESS_STOP: {
        e->ev_proc++;
        if (ev->kind != CT_EV_PROCESS_STOP) {
            note_proc_name(e, ev->pid, ev->name);
        }
        break;
    }

    case CT_EV_IMAGE_LOAD: {
        e->ev_image++;
        if (ev->kernel_image) {
            if (ev->name && ev->name[0] && ev->size)
                mod_add(e, ev->name, ev->addr, ev->size);
        } else if (ev->pid != CT_PID_UNKNOWN && ev->name) {
            /* fallback name source for processes whose start event we missed */
            ct_proc *p = proc_get(e, ev->pid);
            if (p && p->name[0] == 0 && !p->is_idle) {
                const char *dot = strrchr(ev->name, '.');
                if (!dot || (strcmp(dot, ".dll") != 0 && strcmp(dot, ".DLL") != 0))
                    copy_name(p->name, sizeof(p->name), ev->name);
            }
        }
        break;
    }

    case CT_EV_DPC:
    case CT_EV_ISR: {
        int64_t d = ev->ts - ev->start_ts;
        ct_module *m;
        if (ev->kind == CT_EV_DPC) e->ev_dpc++; else e->ev_isr++;
        if (d < 0 || d > e->freq) { e->dpc_suspect++; d = 0; }
        m = mod_by_addr(e, ev->addr);
        if (m) {
            if (ev->kind == CT_EV_DPC) { m->dpc += d; m->dpc_count++; }
            else { m->isr += d; m->isr_count++; }
        } else {
            /* no module table yet (an idle trace has no kernel image loads), so
             * keep the routine address and resolve it later against the live
             * driver list on the machine that recorded. */
            ct_addr *a = addr_get(e, ev->addr);
            if (a) {
                if (ev->kind == CT_EV_DPC) a->dpc += d; else a->isr += d;
                a->count++;
            }
        }
        if (ev->kind == CT_EV_DPC) e->dpc_total += d; else e->isr_total += d;
        break;
    }

    default:
        break;
    }
}

static int cmp_proc(const void *a, const void *b)
{
    const ct_proc *x = (const ct_proc *)a, *y = (const ct_proc *)b;
    if (x->cpu != y->cpu) return (x->cpu < y->cpu) ? 1 : -1;
    return strcmp(x->name, y->name);
}

static int cmp_addr(const void *a, const void *b)
{
    const ct_addr *x = (const ct_addr *)a, *y = (const ct_addr *)b;
    int64_t tx = x->dpc + x->isr, ty = y->dpc + y->isr;
    if (tx != ty) return (tx < ty) ? 1 : -1;
    return 0;
}

static int cmp_mod(const void *a, const void *b)
{
    const ct_module *x = (const ct_module *)a, *y = (const ct_module *)b;
    int64_t tx = x->dpc + x->isr, ty = y->dpc + y->isr;
    if (tx != ty) return (tx < ty) ? 1 : -1;
    return strcmp(x->name, y->name);
}

void ct_engine_finish(ct_engine *e, ct_result *r)
{
    int i;
    size_t k;

    memset(r, 0, sizeof(*r));
    r->ncpu = e->ncpu;
    r->freq = e->freq;
    r->t_first = e->t_first;
    r->t_last = e->t_last;
    r->ev_total = e->ev_total;
    r->ev_cswitch = e->ev_cswitch;
    r->ev_dpc = e->ev_dpc;
    r->ev_isr = e->ev_isr;
    r->ev_proc = e->ev_proc;
    r->ev_thread = e->ev_thread;
    r->ev_image = e->ev_image;
    r->switches_unattributed = e->switches_unattributed;
    r->dpc_suspect = e->dpc_suspect;
    r->have_cswitch = e->have_cswitch;

    /* threads still running when the trace ended */
    for (k = 0; k < e->th_cap; k++) {
        ct_thread_slot *s = &e->th[k];
        if (!s->used || !s->has_in) continue;
        if (s->pid != CT_PID_UNKNOWN) {
            int64_t d = e->t_last - s->in_ts;
            ct_proc *p = (d > 0) ? proc_get(e, s->pid) : NULL;
            if (p) p->cpu += d;
        }
        s->has_in = 0;
    }
    /* processors idle when the trace ended */
    for (i = 0; i < e->ncpu; i++) {
        if (e->idle_start[i] >= 0) {
            int64_t d = e->t_last - e->idle_start[i];
            if (d > 0) e->idle_cpu += d;
            e->idle_start[i] = -1;
        }
    }

    r->idle_cpu = e->idle_cpu;
    r->dpc_total = e->dpc_total;
    r->isr_total = e->isr_total;
    r->freq_stated = e->freq;

    /* copy the process table, skipping the idle pseudo-process */
    r->nprocs = 0;
    if (e->p_n) {
        r->procs = (ct_proc *)calloc(e->p_n, sizeof(ct_proc));
        if (r->procs) {
            for (k = 0; k < e->p_n; k++) {
                if (e->procs[k].is_idle) continue;
                r->procs[r->nprocs++] = e->procs[k];
            }
            qsort(r->procs, r->nprocs, sizeof(ct_proc), cmp_proc);
        }
    }

    r->nmods = 0;
    if (e->m_n) {
        r->mods = (ct_module *)calloc(e->m_n, sizeof(ct_module));
        if (r->mods) {
            memcpy(r->mods, e->mods, e->m_n * sizeof(ct_module));
            r->nmods = e->m_n;
            qsort(r->mods, r->nmods, sizeof(ct_module), cmp_mod);
        }
    }

    r->naddrs = 0;
    if (e->a_n) {
        r->addrs = (ct_addr *)calloc(e->a_n, sizeof(ct_addr));
        if (r->addrs) {
            memcpy(r->addrs, e->addrs, e->a_n * sizeof(ct_addr));
            r->naddrs = e->a_n;
            qsort(r->addrs, r->naddrs, sizeof(ct_addr), cmp_addr);
        }
    }

    r->total_cpu = r->idle_cpu;
    for (k = 0; k < r->nprocs; k++) r->total_cpu += r->procs[k].cpu;
}

void ct_result_free(ct_result *r)
{
    if (!r) return;
    free(r->procs);
    free(r->mods);
    free(r->addrs);
    free(r->classes);
    r->procs = NULL;
    r->mods = NULL;
    r->addrs = NULL;
    r->classes = NULL;
    r->nprocs = r->nmods = r->naddrs = r->nclasses = 0;
}

static ct_module *mod_merge(ct_result *r, const char *name)
{
    size_t i;
    ct_module *m;
    for (i = 0; i < r->nmods; i++) {
        if (strcmp(r->mods[i].name, name) == 0) return &r->mods[i];
    }
    m = (ct_module *)realloc(r->mods, (r->nmods + 1) * sizeof(ct_module));
    if (!m) return NULL;
    r->mods = m;
    m = &r->mods[r->nmods++];
    memset(m, 0, sizeof(*m));
    copy_name(m->name, sizeof(m->name), name);
    return m;
}

void ct_resolve_addresses(ct_result *r, const ct_module *mods, size_t nmods)
{
    size_t i, k, kept = 0;
    if (!r) return;
    for (i = 0; i < r->naddrs; i++) {
        ct_addr a = r->addrs[i];
        const ct_module *hit = NULL;
        if (!a.addr || (a.dpc == 0 && a.isr == 0)) continue;
        for (k = 0; k < nmods; k++) {
            if (mods[k].size == 0) continue;
            if (a.addr >= mods[k].base && a.addr < mods[k].base + mods[k].size) {
                hit = &mods[k];
                break;
            }
        }
        if (!hit) { r->addrs[kept++] = a; continue; }
        {
            ct_module *m = mod_merge(r, hit->name);
            if (m) {
                m->dpc += a.dpc;
                m->isr += a.isr;
                m->dpc_count += a.count;
                if (!m->base) { m->base = hit->base; m->size = hit->size; }
            } else {
                r->addrs[kept++] = a;
            }
        }
    }
    r->naddrs = kept;
    if (r->nmods > 1) qsort(r->mods, r->nmods, sizeof(ct_module), cmp_mod);
}

/* ------------------------------------------------------------------ */
/* growable text buffer                                               */
/* ------------------------------------------------------------------ */

void ct_buf_init(ct_buf *b) { b->p = NULL; b->len = b->cap = 0; }

void ct_buf_free(ct_buf *b) { free(b->p); b->p = NULL; b->len = b->cap = 0; }

void ct_buf_addf(ct_buf *b, const char *fmt, ...)
{
    va_list ap;
    int need;
    for (;;) {
        size_t room = b->cap - b->len;
        va_start(ap, fmt);
        need = vsnprintf(b->p ? b->p + b->len : NULL, room, fmt, ap);
        va_end(ap);
        if (need < 0) return;
        if ((size_t)need + 1 <= room) { b->len += (size_t)need; return; }
        {
            size_t ncap = b->cap ? b->cap : 1024;
            while (ncap < b->len + (size_t)need + 2) ncap *= 2;
            {
                char *np = (char *)xrealloc(b->p, ncap);
                if (!np) return;
                b->p = np;
                b->cap = ncap;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* formatting helpers                                                 */
/* ------------------------------------------------------------------ */

/* A provider GUID as it is normally written: 8-4-4-4-12, from the bytes ETW
 * stores, which are little-endian in the first three groups. */
static void guid_text(const unsigned char *g, char *out, size_t cap)
{
    snprintf(out, cap, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             g[3], g[2], g[1], g[0], g[5], g[4], g[7], g[6],
             g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}

static void group_u64(char *out, size_t cap, uint64_t v)
{
    char tmp[32];
    size_t n = 0, i, o = 0;
    int run;
    if (cap == 0) return;
    if (v == 0) { out[0] = '0'; out[1 < cap ? 1 : 0] = 0; return; }
    while (v && n < sizeof(tmp)) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    run = (int)(n % 3);
    if (run == 0) run = 3;
    for (i = n; i > 0; i--) {
        if (o + 1 < cap) out[o++] = tmp[i - 1];
        if (--run == 0 && i > 1) {
            if (o + 1 < cap) out[o++] = ',';
            run = 3;
        }
    }
    out[o < cap ? o : cap - 1] = 0;
}

/* milliseconds with one decimal, grouped: 18,204.1 */
static void fmt_ms(char *out, size_t cap, double ms)
{
    char ip[32], fp[8];
    char grp[40];
    int neg = ms < 0;
    unsigned long long whole;
    unsigned long long frac;
    if (neg) ms = -ms;
    whole = (unsigned long long)ms;
    frac = (unsigned long long)((ms - (double)whole) * 10.0 + 0.5);
    if (frac >= 10) { whole++; frac = 0; }
    snprintf(ip, sizeof(ip), "%llu", whole);
    snprintf(fp, sizeof(fp), "%llu", frac);
    {
        /* group the integer part by reusing group_u64 */
        group_u64(grp, sizeof(grp), whole);
        (void)ip;
    }
    snprintf(out, cap, "%s%s.%s", neg ? "-" : "", grp, fp);
}

static void fmt_pct(char *out, size_t cap, double num, double den)
{
    if (den <= 0) { snprintf(out, cap, "     -"); return; }
    snprintf(out, cap, "%5.1f%%", num * 100.0 / den);
}

/* ------------------------------------------------------------------ */
/* report                                                             */
/* ------------------------------------------------------------------ */

/* The first thing in the report, before any numbers: whether the recording is
 * the recording that was asked for. */
static void append_status(const ct_result *r, ct_buf *out)
{
    if (r->status == CT_REC_OK) return;
    if (r->requested_sec > 0.0)
        ct_buf_addf(out, "%s: recorded %.1f s of %.0f s requested\n\n",
                    ct_rec_status_text((ct_rec_status)r->status),
                    ct_wall_ms(r) / 1000.0, r->requested_sec);
    else
        ct_buf_addf(out, "%s\n\n", ct_rec_status_text((ct_rec_status)r->status));
}

static void append_header(const ct_result *r, const char *title, ct_buf *out)
{
    char a[64], b[64], c[64], d[64], e[64], f[64];
    double wall = ct_wall_ms(r);
    double avail = wall * (double)r->ncpu;

    ct_buf_addf(out, "CostTrace %s  -  %s\n", CT_VERSION_STR, title ? title : "trace");
    fmt_ms(f, sizeof(f), avail);
    ct_buf_addf(out, "Trace span %.2f s    CPUs %d    CPU available %s ms\n",
                wall / 1000.0, r->ncpu, f);

    group_u64(a, sizeof(a), r->ev_total);
    group_u64(b, sizeof(b), r->ev_cswitch);
    group_u64(c, sizeof(c), r->ev_proc);
    group_u64(d, sizeof(d), r->ev_thread);
    group_u64(e, sizeof(e), r->ev_image);
    ct_buf_addf(out, "Events %s  (CSwitch %s, process %s, thread %s, image %s)\n",
                a, b, c, d, e);
    if (r->session_sec > 0.1 && r->covered_sec > 0.0) {
        if (r->covered_sec < r->session_sec * 0.9)
            ct_buf_addf(out,
                "Coverage: these events span %.2f s of a %.2f s session  <-- INCOMPLETE\n"
                "          Part of the trace is missing, so the totals below are too low.\n",
                r->covered_sec, r->session_sec);
        else
            ct_buf_addf(out, "Coverage: %.2f s of a %.2f s session\n",
                        r->covered_sec, r->session_sec);
    }
    if (r->freq_recalibrated) {
        ct_buf_addf(out, "Clock: the trace states %lld Hz but its timestamps say %lld Hz;\n"
                         "       using the timestamps, so the durations are in the right units.\n",
                    (long long)r->freq_stated, (long long)r->freq);
    }
}

static void append_check(const ct_result *r, ct_buf *out)
{
    char m1[48], m2[48], pct[24];
    double wall = ct_wall_ms(r);
    double avail = wall * (double)r->ncpu;
    double accounted = ct_ms(r->total_cpu, r->freq);
    double ratio = avail > 0 ? accounted / avail : 0.0;

    fmt_ms(m1, sizeof(m1), accounted);
    fmt_ms(m2, sizeof(m2), avail);
    snprintf(pct, sizeof(pct), "%.1f%%", ratio * 100.0);

    ct_buf_addf(out, "\n");
    if (!r->have_cswitch) {
        ct_buf_addf(out,
            "NO CONTEXT SWITCH EVENTS IN THIS TRACE.\n"
            "Nothing can be attributed. Record the trace with CostTrace itself\n"
            "(costtrace idle <seconds>) or with the CostTrace boot profile.\n"
            "Run `costtrace probe <file.etl>` to see what the trace does contain.\n");
        return;
    }
    if (ratio >= 0.97 && ratio <= 1.03) {
        ct_buf_addf(out, "Accounted for %s ms of %s ms available (%s)  OK\n", m1, m2, pct);
    } else {
        ct_buf_addf(out,
            "Accounted for %s ms of %s ms available (%s)  OUT OF RANGE\n"
            "Expected 97-103%%. A lower number means context switch events were\n"
            "dropped or the clock frequency is wrong; do not trust the table.\n",
            m1, m2, pct);
    }
    if (r->switches_unattributed)
        ct_buf_addf(out, "Switches with no known start: %llu\n",
                    (unsigned long long)r->switches_unattributed);
    if (r->dpc_suspect)
        ct_buf_addf(out, "DPC/ISR samples dropped as impossible (over one second): %llu\n",
                    (unsigned long long)r->dpc_suspect);
}

static const char *proc_label(const ct_proc *p, char *buf, size_t cap)
{
    if (p->name[0]) return p->name;
    snprintf(buf, cap, "pid:%u", p->pid);
    return buf;
}

static const char *svc_or_dash(const ct_proc *p)
{
    return p->services[0] ? p->services : "-";
}

static void trunc_name(const char *src, char *dst, size_t cap, size_t width)
{
    size_t n = strlen(src);
    if (n <= width) { copy_name(dst, cap, src); return; }
    if (width < 4) { copy_name(dst, cap, src); return; }
    memcpy(dst, src, width - 2);
    dst[width - 2] = '.';
    dst[width - 1] = '.';
    dst[width] = 0;
}

void ct_report_text(const ct_result *r, const char *title, int topn, ct_buf *out)
{
    size_t i, n;
    double avail, busy;
    char nm[CT_MAX_NAME], lab[32];
    char p1[24], p2[24], p3[24], p4[24];
    int shown = 0;

    append_status(r, out);
    append_header(r, title, out);
    if (!r->have_cswitch) { append_check(r, out); return; }

    avail = ct_wall_ms(r) * (double)r->ncpu;
    busy = ct_ms(r->total_cpu - r->idle_cpu, r->freq);

    n = r->nprocs;
    ct_buf_addf(out, "\nCPU time by process%s\n",
                (topn > 0 && (size_t)topn < n) ? " (top rows, rest summed at the bottom)" : "");
    ct_buf_addf(out, "  #  %-34s %7s %12s %8s %8s %10s  %s\n",
                "PROCESS", "PID", "CPU ms", "TOTAL", "BUSY", "SWITCHES", "SERVICES");

    for (i = 0; i < n; i++) {
        const ct_proc *p = &r->procs[i];
        char ms[48];
        if (topn > 0 && shown >= topn) break;
        shown++;
        trunc_name(proc_label(p, lab, sizeof(lab)), nm, sizeof(nm), 34);
        fmt_ms(ms, sizeof(ms), ct_ms(p->cpu, r->freq));
        fmt_pct(p1, sizeof(p1), ct_ms(p->cpu, r->freq), avail);
        fmt_pct(p2, sizeof(p2), ct_ms(p->cpu, r->freq), busy);
        group_u64(p3, sizeof(p3), p->switches);
        ct_buf_addf(out, "%3d  %-34s %7u %12s %8s %8s %10s  %s\n",
                    shown, nm, p->pid, ms, p1, p2, p3, svc_or_dash(p));
    }
    if (topn > 0 && n > (size_t)shown) {
        int64_t rest = 0;
        char ms[48];
        for (i = (size_t)shown; i < n; i++) rest += r->procs[i].cpu;
        fmt_ms(ms, sizeof(ms), ct_ms(rest, r->freq));
        fmt_pct(p1, sizeof(p1), ct_ms(rest, r->freq), avail);
        fmt_pct(p2, sizeof(p2), ct_ms(rest, r->freq), busy);
        ct_buf_addf(out, "     %-34s %7s %12s %8s %8s\n",
                    "(other processes)", "", ms, p1, p2);
    }

    fmt_ms(p1, sizeof(p1), ct_ms(r->idle_cpu, r->freq));
    fmt_pct(p2, sizeof(p2), ct_ms(r->idle_cpu, r->freq), avail);
    fmt_ms(p3, sizeof(p3), busy);
    ct_buf_addf(out, "     %-34s %7s %12s %8s %8s\n", "IDLE", "", p1, p2, "");
    ct_buf_addf(out, "     %-34s %7s %12s %8s %8s\n", "BUSY (all processes)", "", p3, "", "");

    append_check(r, out);

    /* What the events weigh. This is the answer to "what is the file made of":
     * the payload bytes actually decoded, class by class, next to the file size. */
    if (r->nclasses) {
        size_t k;
        char b[48], c1[48], mb[32];
        uint64_t total_count = 0, undecoded_count = 0;
        ct_buf_addf(out, "\nWhat the events weigh\n");
        ct_buf_addf(out, "  %-28s %5s %12s %14s %8s\n", "CLASS", "TYPE", "EVENTS", "BYTES", "MB");
        for (k = 0; k < r->nclasses && k < 12; k++) {
            const ct_class *c = &r->classes[k];
            char nm2[40], nm3[44];
            trunc_name(c->name, nm2, sizeof(nm2), 28);
            /* A class this tool does not decode is marked, so nobody has to
             * guess whether a row with a strange name matters to the times. */
            if (!c->decoded) {
                snprintf(nm3, sizeof(nm3), "? %s", nm2);
                trunc_name(nm3, nm2, sizeof(nm2), 28);
                undecoded_count += c->count;
            }
            group_u64(b, sizeof(b), c->count);
            group_u64(c1, sizeof(c1), c->bytes);
            total_count += c->count;
            ct_buf_addf(out, "  %-28s %5d %12s %14s %8.2f\n", nm2, c->type, b, c1,
                        (double)c->bytes / (1024.0 * 1024.0));
        }
        if (undecoded_count) {
            group_u64(b, sizeof(b), undecoded_count);
            ct_buf_addf(out,
                "  ? marks a class this tool does not decode. Those events are in the file\n"
                "  and counted above, and none of them feed the times in this report.\n");
            for (k = 0; k < r->nclasses; k++) {
                const ct_class *c = &r->classes[k];
                char g[40];
                if (c->decoded) continue;
                guid_text(c->guid, g, sizeof(g));
                ct_buf_addf(out, "  ? %s, type %d, provider %s\n",
                            c->name[0] ? c->name : "(no name on this machine)", c->type, g);
            }
            ct_buf_addf(out, "  %s events are in classes this tool does not decode.\n", b);
        }
        group_u64(b, sizeof(b), total_count);
        group_u64(c1, sizeof(c1), r->event_bytes);
        snprintf(mb, sizeof(mb), "%.2f", (double)r->event_bytes / (1024.0 * 1024.0));
        ct_buf_addf(out, "  %-28s %5s %12s %14s %8s\n", "all events", "", b, c1, mb);
        if (r->file_bytes) {
            snprintf(mb, sizeof(mb), "%.2f", (double)r->file_bytes / (1024.0 * 1024.0));
            group_u64(c1, sizeof(c1), r->file_bytes);
            ct_buf_addf(out, "  %-28s %5s %12s %14s %8s\n", "file on disk", "", "", c1, mb);
            ct_buf_addf(out,
                "  Bytes are what each event weighs, read from the file; the file also holds\n"
                "  buffer headers and padding, so the two totals are close but never equal.\n");
            if (r->event_bytes * 2 < r->file_bytes)
                ct_buf_addf(out,
                    "  The file is much larger than the events in it: space was reserved and\n"
                    "  not filled, or part of the file was not read. The events are the data.\n");
        }
    }

    /* driver DPC/ISR time, when the trace has it */
    if (r->nmods && (r->dpc_total > 0 || r->isr_total > 0)) {
        int printed = 0;
        ct_buf_addf(out,
            "\nDPC/ISR time by driver\n"
            "  (this time is already inside the process rows above; it is not additive)\n");
        ct_buf_addf(out, "  #  %-26s %10s %10s %10s  %s\n",
                    "DRIVER", "DPC ms", "ISR ms", "COUNT", "SERVICE");
        for (i = 0; i < r->nmods; i++) {
            const ct_module *m = &r->mods[i];
            char a[48], b[48], c[48];
            if (m->dpc == 0 && m->isr == 0) continue;
            if (topn > 0 && printed >= topn) break;
            printed++;
            trunc_name(m->name, nm, sizeof(nm), 26);
            fmt_ms(a, sizeof(a), ct_ms(m->dpc, r->freq));
            fmt_ms(b, sizeof(b), ct_ms(m->isr, r->freq));
            group_u64(c, sizeof(c), m->dpc_count + m->isr_count);
            ct_buf_addf(out, "%3d  %-26s %10s %10s %10s  %s\n",
                        printed, nm, a, b, c, m->service[0] ? m->service : "-");
        }
        fmt_ms(p4, sizeof(p4), ct_ms(r->dpc_total + r->isr_total, r->freq));
        ct_buf_addf(out, "     %-26s %10s\n", "all drivers (DPC+ISR)", p4);
        if (r->naddrs) {
            int64_t rest = 0;
            size_t k;
            for (k = 0; k < r->naddrs; k++) rest += r->addrs[k].dpc + r->addrs[k].isr;
            fmt_ms(p1, sizeof(p1), ct_ms(rest, r->freq));
            ct_buf_addf(out, "     %-26s %10s   (%llu routine%s matched no loaded driver)\n",
                        "unmatched", p1, (unsigned long long)r->naddrs,
                        r->naddrs == 1 ? "" : "s");
        }
    } else if (r->ev_dpc || r->ev_isr) {
        ct_buf_addf(out,
            "\nDPC/ISR: %llu events, but none could be matched to a driver. The trace has no\n"
            "kernel image load events (an idle trace starts long after the drivers loaded),\n"
            "and the live driver list was not available to resolve the addresses.\n",
            (unsigned long long)(r->ev_dpc + r->ev_isr));
    }
}

void ct_report_csv(const ct_result *r, ct_buf *out)
{
    if (r->status != CT_REC_OK) {
        if (r->requested_sec > 0.0)
            ct_buf_addf(out, "# %s: recorded %.1f s of %.0f s requested\n",
                        ct_rec_status_text((ct_rec_status)r->status),
                        ct_wall_ms(r) / 1000.0, r->requested_sec);
        else
            ct_buf_addf(out, "# %s\n", ct_rec_status_text((ct_rec_status)r->status));
    }
    size_t i;
    double avail = ct_wall_ms(r) * (double)r->ncpu;
    double busy = ct_ms(r->total_cpu - r->idle_cpu, r->freq);
    ct_buf_addf(out, "process,pid,services,cpu_ms,pct_total,pct_busy,switches\n");
    for (i = 0; i < r->nprocs; i++) {
        const ct_proc *p = &r->procs[i];
        double ms = ct_ms(p->cpu, r->freq);
        char lab[32];
        /* the same label the text table uses, so the two outputs agree */
        const char *nm = proc_label(p, lab, sizeof(lab));
        ct_buf_addf(out, "\"%s\",%u,\"%s\",%.1f,%.2f,%.2f,%llu\n",
                    nm, p->pid, p->services, ms,
                    avail > 0 ? ms * 100.0 / avail : 0.0,
                    busy > 0 ? ms * 100.0 / busy : 0.0,
                    (unsigned long long)p->switches);
    }
    ct_buf_addf(out, "\"IDLE\",0,\"\",%.1f,%.2f,0,0\n",
                ct_ms(r->idle_cpu, r->freq),
                avail > 0 ? ct_ms(r->idle_cpu, r->freq) * 100.0 / avail : 0.0);
}

/* ------------------------------------------------------------------ */
/* diff                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    char    name[CT_MAX_NAME];
    int64_t a, b;
} ct_diffrow;

static int diff_find(ct_diffrow *rows, size_t n, const char *name)
{
    size_t i;
    for (i = 0; i < n; i++) if (strcmp(rows[i].name, name) == 0) return (int)i;
    return -1;
}

static size_t collect(const ct_result *r, ct_diffrow **out)
{
    size_t i, n = 0, cap = r->nprocs + 1;
    ct_diffrow *rows = (ct_diffrow *)calloc(cap, sizeof(*rows));
    if (!rows) { *out = NULL; return 0; }
    for (i = 0; i < r->nprocs; i++) {
        const ct_proc *p = &r->procs[i];
        char lab[32];
        const char *nm = proc_label(p, lab, sizeof(lab));
        int idx = diff_find(rows, n, nm);
        if (idx < 0) {
            idx = (int)n++;
            memset(&rows[idx], 0, sizeof(rows[idx]));
            copy_name(rows[idx].name, sizeof(rows[idx].name), nm);
        }
        rows[idx].a += p->cpu;
    }
    *out = rows;
    return n;
}

static int cmp_diff(const void *pa, const void *pb)
{
    const ct_diffrow *x = (const ct_diffrow *)pa, *y = (const ct_diffrow *)pb;
    int64_t dx = x->b - x->a, dy = y->b - y->a;
    int64_t ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if (ax != ay) return (ax < ay) ? 1 : -1;
    return strcmp(x->name, y->name);
}

static size_t build_diff(const ct_result *a, const ct_result *b, ct_diffrow **out)
{
    ct_diffrow *ra = NULL, *rb = NULL;
    size_t na = collect(a, &ra), nb = collect(b, &rb);
    ct_diffrow *rows = (ct_diffrow *)calloc(na + nb + 1, sizeof(*rows));
    size_t n = 0, i;

    if (!rows) { free(ra); free(rb); *out = NULL; return 0; }
    for (i = 0; i < na; i++) {
        int idx = diff_find(rows, n, ra[i].name);
        if (idx < 0) { idx = (int)n++; memset(&rows[idx], 0, sizeof(rows[idx]));
                       copy_name(rows[idx].name, sizeof(rows[idx].name), ra[i].name); }
        rows[idx].a += ra[i].a;
    }
    for (i = 0; i < nb; i++) {
        int idx = diff_find(rows, n, rb[i].name);
        if (idx < 0) { idx = (int)n++; memset(&rows[idx], 0, sizeof(rows[idx]));
                       copy_name(rows[idx].name, sizeof(rows[idx].name), rb[i].name); }
        rows[idx].b += rb[i].a;   /* collect() always fills .a; this is the "after" side */
    }
    free(ra); free(rb);
    qsort(rows, n, sizeof(*rows), cmp_diff);
    *out = rows;
    return n;
}

void ct_diff_text(const ct_result *a, const ct_result *b,
                  const char *label_a, const char *label_b, int topn, ct_buf *out)
{
    ct_diffrow *rows = NULL;
    size_t n = build_diff(a, b, &rows), i;
    int shown = 0;
    double ma, mb;
    char x[48], y[48], z[48], w[24], nm[CT_MAX_NAME];

    ma = ct_ms(a->total_cpu - a->idle_cpu, a->freq);
    mb = ct_ms(b->total_cpu - b->idle_cpu, b->freq);

    double wall_a = ct_wall_ms(a) / 1000.0, wall_b = ct_wall_ms(b) / 1000.0;
    double pct_a = ct_accounted_pct(a), pct_b = ct_accounted_pct(b);
    double longer = wall_a > wall_b ? wall_a : wall_b;
    double shorter = wall_a > wall_b ? wall_b : wall_a;
    int spans_differ = longer > 0.0 && (longer - shorter) / longer > CT_DIFF_SPAN_TOLERANCE;

    ct_buf_addf(out, "CostTrace %s  -  before / after\n", CT_VERSION_STR);
    fmt_ms(x, sizeof(x), ma);
    ct_buf_addf(out, "Before: %s\n        covers %.2f s, %d CPUs, busy %s ms, accounted %.1f%%%s\n",
                label_a ? label_a : "a", wall_a, a->ncpu, x, pct_a * 100.0,
                ct_accounted_ok(pct_a) ? "" : "  OUT OF RANGE");
    fmt_ms(x, sizeof(x), mb);
    ct_buf_addf(out, "After:  %s\n        covers %.2f s, %d CPUs, busy %s ms, accounted %.1f%%%s\n",
                label_b ? label_b : "b", wall_b, b->ncpu, x, pct_b * 100.0,
                ct_accounted_ok(pct_b) ? "" : "  OUT OF RANGE");
    fmt_ms(x, sizeof(x), mb - ma);
    snprintf(w, sizeof(w), "%+.1f%%", ma > 0 ? (mb - ma) * 100.0 / ma : 0.0);
    ct_buf_addf(out, "Change in busy CPU: %s ms  (%s)\n", x, w);
    if (spans_differ) {
        ct_buf_addf(out,
            "\nTHESE TRACES ARE NOT THE SAME LENGTH: %.2f s against %.2f s, %.1f%% apart.\n"
            "A longer recording has more time to spend, so the millisecond columns below\n"
            "are not a fair comparison. The per-second columns are, and the last column\n"
            "is the change that matters. For a before/after measurement, record both runs\n"
            "for the same number of seconds.\n",
            wall_a, wall_b, (longer - shorter) * 100.0 / longer);
    }
    if (!ct_accounted_ok(pct_a) || !ct_accounted_ok(pct_b)) {
        ct_buf_addf(out,
            "\nONE OF THESE TRACES DID NOT ACCOUNT FOR ITS TIME (see OUT OF RANGE above).\n"
            "Comparing against a trace that failed its own check compares against a\n"
            "number this tool cannot vouch for. Re-record it before trusting the deltas.\n");
    }
    ct_buf_addf(out, "\n");

    if (!a->have_cswitch || !b->have_cswitch) {
        ct_buf_addf(out, "One of the traces has no context switch events; nothing to compare.\n");
        free(rows);
        return;
    }

    ct_buf_addf(out, "  #  %-24s %11s %11s %11s %9s %9s %9s\n",
                "PROCESS", "BEFORE ms", "AFTER ms", "DELTA ms", "CHANGE", "BEFORE /s", "AFTER /s");
    for (i = 0; i < n; i++) {
        double va = ct_ms(rows[i].a, a->freq), vb = ct_ms(rows[i].b, b->freq);
        char r1[24], r2[24];
        if (topn > 0 && shown >= topn) break;
        if (va == 0.0 && vb == 0.0) continue;
        shown++;
        trunc_name(rows[i].name, nm, sizeof(nm), 24);
        fmt_ms(x, sizeof(x), va);
        fmt_ms(y, sizeof(y), vb);
        fmt_ms(z, sizeof(z), vb - va);
        if (va <= 0.0) snprintf(w, sizeof(w), "new");
        else snprintf(w, sizeof(w), "%+.1f%%", (vb - va) * 100.0 / va);
        /* Time per second of recording: the only figure that compares two
         * traces of different length. */
        if (wall_a > 0.0) snprintf(r1, sizeof(r1), "%.1f", va / wall_a);
        else snprintf(r1, sizeof(r1), "-");
        if (wall_b > 0.0) snprintf(r2, sizeof(r2), "%.1f", vb / wall_b);
        else snprintf(r2, sizeof(r2), "-");
        ct_buf_addf(out, "%3d  %-24s %11s %11s %11s %9s %9s %9s\n",
                    shown, nm, x, y, z, w, r1, r2);
    }
    if (topn > 0 && n > (size_t)shown)
        ct_buf_addf(out, "     ... %llu more processes not shown\n",
                    (unsigned long long)(n - (size_t)shown));
    free(rows);
}

void ct_diff_csv(const ct_result *a, const ct_result *b, ct_buf *out)
{
    ct_diffrow *rows = NULL;
    size_t n = build_diff(a, b, &rows), i;
    double wall_a = ct_wall_ms(a) / 1000.0, wall_b = ct_wall_ms(b) / 1000.0;
    ct_buf_addf(out, "process,before_ms,after_ms,delta_ms,change_pct,before_ms_per_s,after_ms_per_s\n");
    for (i = 0; i < n; i++) {
        double va = ct_ms(rows[i].a, a->freq), vb = ct_ms(rows[i].b, b->freq);
        if (va == 0.0 && vb == 0.0) continue;
        ct_buf_addf(out, "\"%s\",%.1f,%.1f,%.1f,%.1f,%.1f,%.1f\n", rows[i].name, va, vb, vb - va,
                    va > 0 ? (vb - va) * 100.0 / va : 0.0,
                    wall_a > 0.0 ? va / wall_a : 0.0, wall_b > 0.0 ? vb / wall_b : 0.0);
    }
    free(rows);
}

/* ------------------------------------------------------------------ */
/* stopping a recording                                               */
/* ------------------------------------------------------------------ */

ct_stop ct_stop_decide(double elapsed_s, const ct_stop_state *s)
{
    if (s->watchdog) return CT_STOP_WATCHDOG;
    if (s->signalled) return CT_STOP_SIGNAL;
    if (s->have_data && s->buffer_size >= 4096 && s->cap_mb) {
        unsigned long long cap = (unsigned long long)s->cap_mb * 1024ULL * 1024ULL;
        if (s->data_bytes >= cap) return CT_STOP_CAP;
    }
    /* Deliberately absent: s->file_bytes. See the note in the header. */
    if (s->seconds > 0 && elapsed_s >= (double)s->seconds) return CT_STOP_TIME;
    return CT_GO;
}

const char *ct_stop_why(ct_stop d)
{
    switch (d) {
    case CT_STOP_TIME:     return "the recording ran for the time it was asked for";
    case CT_STOP_SIGNAL:   return "Ctrl+C was pressed";
    case CT_STOP_CAP:      return "the data reached the size cap";
    case CT_STOP_WATCHDOG: return "the deadline thread stopped it, so the normal stop did not run";
    default:               return "nothing stopped it";
    }
}

void ct_stop_lines(ct_buf *out, double elapsed_s, const ct_stop_state *s)
{
    ct_stop d = ct_stop_decide(elapsed_s, s);
    if (s->have_data) {
        double mb = (double)s->data_bytes / (1024.0 * 1024.0);
        unsigned long long nbuf = s->buffer_size ? s->data_bytes / s->buffer_size : 0;
        /* Buffers carry whatever padding they have, so this is the bytes the
         * session flushed, not the bytes the events weigh: the report below is
         * that second number, and the two are not the same thing. */
        ct_buf_addf(out, "  buffer bytes: %.1f MB in %llu buffers of %.0f KB "
                         "(the size Windows reports, not the one requested), %.2f MB/s, cap %u MB\n",
                    mb, nbuf, (double)s->buffer_size / 1024.0,
                    elapsed_s > 0 ? mb / elapsed_s : 0.0, s->cap_mb);
        ct_buf_addf(out, "  events lost: %llu, buffers lost: %llu\n",
                    (unsigned long long)s->events_lost, (unsigned long long)s->buffers_lost);
    } else {
        /* No usable buffer size came back, so there is no byte figure to give. */
        ct_buf_addf(out, "  buffers written: %llu, events lost: %llu, buffers lost: %llu\n",
                    (unsigned long long)s->buffers_written,
                    (unsigned long long)s->events_lost, (unsigned long long)s->buffers_lost);
        ct_buf_addf(out, "  buffer bytes: unknown, the session did not report a buffer size\n");
    }
    if (s->allocated_bytes && s->allocated_bytes < s->file_bytes / 2) {
        ct_buf_addf(out, "  the file occupies %.1f MB of disk, not the %.1f MB it claims\n",
                    (double)s->allocated_bytes / (1024.0 * 1024.0),
                    (double)s->file_bytes / (1024.0 * 1024.0));
    }
    ct_buf_addf(out, "  file on disk: %.1f MB%s\n", (double)s->file_bytes / (1024.0 * 1024.0),
                (!s->have_data || s->file_bytes > s->data_bytes * 2)
                    ? "  (space the trace reserved, not the size of the data)"
                    : "");
    ct_buf_addf(out, "  stopped because %s\n", ct_stop_why(d));
    if (s->stall_s > 0.0)
        ct_buf_addf(out, "  the session stopped writing at %.1f s: nothing reached the file after that\n",
                    s->stall_s);
    /* Only worth saying when the recording is actually short. On a complete run
     * the kernel logger always reports as gone by the time the stop lands, and
     * printing that on a good run is what made the truncated ones look normal. */
    if (!s->was_running && s->span_s > 0.0 && s->span_s < elapsed_s - 2.0)
        ct_buf_addf(out, "  the session had already ended on its own before the stop was asked for\n");
    if (s->span_s > 0.0) {
        ct_buf_addf(out, "  the last event in the file is at %.1f s of the %.1f s recorded",
                    s->span_s, elapsed_s);
        if (s->span_s < elapsed_s - 2.0 && !s->was_running)
            ct_buf_addf(out, "; the session ended there and wrote nothing more\n");
        else if (s->span_s < elapsed_s - 0.5)
            ct_buf_addf(out, "; events stop there and the gap is unexplained\n");
        else
            ct_buf_addf(out, "\n");
    }
    if (d == CT_STOP_TIME)
        ct_buf_addf(out, "  the %d s that was asked for was recorded\n", s->seconds);
    if (d == CT_STOP_CAP)
        ct_buf_addf(out, "  short of the %d s asked for; the size cap stopped it\n", s->seconds);
}

void ct_classes_set(ct_result *r, const ct_class *in, size_t n)
{
    size_t i, j;
    ct_class *cl;
    free(r->classes);
    r->classes = NULL;
    r->nclasses = 0;
    r->event_bytes = 0;
    if (!in || !n) return;
    cl = (ct_class *)calloc(n, sizeof(ct_class));
    if (!cl) return;
    for (i = 0; i < n; i++) cl[i] = in[i];
    for (i = 0; i + 1 < n; i++)
        for (j = i + 1; j < n; j++)
            if (cl[j].bytes > cl[i].bytes) {
                ct_class t = cl[i];
                cl[i] = cl[j];
                cl[j] = t;
            }
    for (i = 0; i < n; i++) r->event_bytes += cl[i].bytes;
    r->classes = cl;
    r->nclasses = n;
}


unsigned ct_buffer_bytes(unsigned kb)
{
    if (kb > (0xFFFFFFFFu / 1024u)) return 0xFFFFFFFFu;   /* never wrap */
    return kb * 1024u;
}

const char *ct_rec_status_text(ct_rec_status s)
{
    switch (s) {
    case CT_REC_TRUNCATED: return "INCOMPLETE";
    case CT_REC_STOPPED:   return "PARTIAL, stopped by hand";
    case CT_REC_CAPPED:    return "PARTIAL, stopped at the size cap";
    default:               return "COMPLETE";
    }
}
