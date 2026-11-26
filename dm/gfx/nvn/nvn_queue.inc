#include "nvn_capture.h"
#include "nvn_hmap.h"
#include <sys/prctl.h>

#ifdef __APPLE__
void *objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void *);
#else
static void *objc_autoreleasePoolPush(void) { return NULL; }   // Android: no Objective-C objects to drain
static void objc_autoreleasePoolPop(void *p) { (void)p; }
#endif

// Ready continuations of NVN queues share the renderer's one ordered Metal queue.
// An unresolved wait parks its queue, never the submitting CPU or another queue.
typedef struct nq_receipt { unsigned refs, published; uint64_t fence, present, frame; } nq_receipt;   /* frame: the game frame it was made in (DM_NVN_SYNCLOG) */
typedef struct nq_node {
    struct nq_node *next;
    uint8_t *bytes; size_t length, capacity;
    unsigned kind, mode, closed, waiting; volatile uint32_t *event; uint32_t value;
    uint64_t wait_fence, event_predecessor; unsigned wait_kind; const sync_t *sync_source; nq_receipt *receipt;
    tex_t texture; double period; int crop[4];
} nq_node;
typedef struct nq_owned { struct nq_owned *next; unsigned kind; uint64_t data[]; } nq_owned;
typedef struct nq_job { struct nq_job *next; nq_node *first, *last; nq_receipt *receipt; nq_owned *owned; nvn_hmap objects; uint64_t frame; } nq_job;
static void nq_job_free(nq_job *j) {
    for(nq_owned *o=j->owned,*next;o;o=next) { next=o->next; if(o->kind==CAP_K_PROG) mtl_prog_unpin((prog_t *)o->data); else if(o->kind==CAP_K_TEX) mtl_tex_unpin(((tex_t *)o->data)->serial); free(o); }
    free(j->objects.keys); free(j->objects.vals); free(j);
}
#ifdef __ANDROID__
// The Vulkan replay records a submission on its own thread after mtl_exec returns (vka_worker.c keeps the handle), so the bytes and the job's snapshot copies
// (programs, textures the bytes point at) must outlive that: freed once the submission's fence is done (vka_after), not when this thread moves on
void vka_after(uint64_t fence, void (*fn)(void *), void *arg);
int vka_oq_immediate_sync(void);
static void nq_job_free_cb(void *j) { nq_job_free(j); }
#define NQ_JOB_FREE(j, f) vka_after((f), nq_job_free_cb, (j))
#define NQ_BYTES_FREE(b, f) do { if ((f) && (b)) vka_after((f), free, (b)); else free(b); } while (0)
#else
#define NQ_JOB_FREE(j, f) nq_job_free(j)
#define NQ_BYTES_FREE(b, f) free(b)
#endif
static int nq_snapshot_address(void *ctx,uint64_t *field,uint64_t len,int writable) { (void)ctx;(void)field;(void)len;(void)writable;return 1; }
static int nq_snapshot_object(void *ctx,int kind,uint64_t *field,uint8_t *payload,uint32_t size) {
    (void)payload;(void)size; nq_job *j=ctx; if(!*field || (kind!=CAP_K_PROG && kind!=CAP_K_TEX)) return 1;
    uint64_t key[2]={*field,(unsigned)kind}; nq_owned *o=nvn_hm_get(&j->objects,key);
    if(!o) {
        size_t bytes=kind==CAP_K_PROG?sizeof(prog_t):sizeof(tex_t); o=calloc(1,sizeof *o+bytes); if(!o) die("queue descriptor allocation failed");
        o->kind=kind; o->next=j->owned; j->owned=o;
        if(kind==CAP_K_PROG) mtl_prog_snapshot((prog_t *)o->data,(const prog_t *)(uintptr_t)*field);
        else { memcpy(o->data,(const void *)(uintptr_t)*field,bytes); mtl_tex_pin(((tex_t *)o->data)->serial); }
        nvn_hm_put(&j->objects,key,o);
    }
    *field=(uintptr_t)o->data;return 1;
}
static const cap_ops nq_snapshot_ops={nq_snapshot_address,nq_snapshot_object};
typedef struct nq_queue {
    struct nq_queue *next; uint64_t serial, physical, present; int origin;
    nq_job *first, *last; nq_receipt *tail;
} nq_queue;
static pthread_mutex_t nq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t nq_cv = PTHREAD_COND_INITIALIZER;
static pthread_once_t nq_once = PTHREAD_ONCE_INIT;
static nq_queue *nq_queues;
// The last GPU write of each event word not yet landed: its submission's fence, and for a WRITE signal the value it leaves (exact). A wait the queued value satisfies needs no
// completion: its continuation is encoded after the writer's on the one ordered Metal queue, as the next submission of one NVN queue is, and memory the writer's completion lands
// on the CPU (reports, render-target readbacks) is that same in-flight case. An ADD's result depends on the writes landing before it, so such a wait still waits for them
typedef struct nq_event_write { struct nq_event_write *next; volatile uint32_t *word; uint64_t fence; uint32_t value; int exact; } nq_event_write;
static nq_event_write *nq_event_writes;
static uint64_t nq_event_pending(volatile uint32_t *word) { for(nq_event_write *w=nq_event_writes;w;w=w->next) if(w->word==word) return w->fence; return 0; }
static nq_event_write *nq_event_write_of(volatile uint32_t *word) { nq_event_write *w=nq_event_writes; while(w && w->word!=word) w=w->next; return w; }
static void nq_event_issued(volatile uint32_t *word,uint64_t fence,unsigned mode,uint32_t value) {
    nq_event_write *w=nq_event_write_of(word);
    if(!w) { w=calloc(1,sizeof *w); if(!w) die("event ordering allocation failed"); w->word=word; w->next=nq_event_writes; nq_event_writes=w; }
    w->fence=fence; w->value=value; w->exact=mode==0;
}

enum { NQ_COMMANDS, NQ_EVENT, NQ_SYNC, NQ_FENCE, NQ_PRESENT };
static nq_receipt *nq_new(void) { nq_receipt *r=calloc(1,sizeof *r); if(!r) die("queue receipt allocation failed"); r->refs=1; r->frame=dm_nvn_frame_count(); return r; }
static void nq_put(nq_receipt *r) { if(r && !--r->refs) free(r); }
static void nq_set_sync(sync_t *s,nq_receipt *r) { if(s->fenced==3) nq_put((nq_receipt *)(uintptr_t)s->fence); r->refs++; s->fence=(uintptr_t)r; s->fenced=3; }
static int nq_bypass_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("DM_NQ_BYPASS");
        v = e && *e ? atoi(e) != 0 : 0;
    }
    return v;
}
void nvn_sync_release(sync_t *s) { if(nq_bypass_on() && s->fenced!=3) { s->fenced=0; s->fence=0; return; } pthread_mutex_lock(&nq_mu); if(s->fenced==3) nq_put((nq_receipt *)(uintptr_t)s->fence); s->fenced=0; s->fence=0; pthread_mutex_unlock(&nq_mu); }
static nq_queue *nq_get(queue_t *q) {
    nq_queue *p=nq_queues; while(p && p->serial!=q->serial) p=p->next;
    if(!p) { p=calloc(1,sizeof *p); if(!p) die("queue state allocation failed"); p->serial=q->serial; p->origin=q->origin_ll; p->next=nq_queues; nq_queues=p; }
    return p;
}
static void nq_publish(nq_receipt *r,uint64_t fence) { r->fence=fence; r->published=1; pthread_cond_broadcast(&nq_cv); }
static int nq_predicate(uint32_t current,unsigned mode,uint32_t target) { return mode==0 ? current==target : (uint32_t)(current-target)<0x80000000u; }
static int nq_sync_encoded(const sync_t *s,uint64_t *fence) {
    if(s->fenced==3) { nq_receipt *r=(nq_receipt *)(uintptr_t)s->fence; if(!r->published) return 0; *fence=r->fence; return 1; }
    if(!s->fenced) return 0; *fence=s->fence; return 1;
}
void nvn_queue_gpu_progress(void) {
    pthread_mutex_lock(&nq_mu); uint64_t done=mtl_completed_fence(); nq_event_write **p=&nq_event_writes;
    while(*p) { nq_event_write *w=*p; if(w->fence<=done) { *p=w->next; free(w); } else p=&w->next; }
    pthread_cond_broadcast(&nq_cv); pthread_mutex_unlock(&nq_mu);
}
static void nq_event_publish(volatile uint32_t *word,unsigned mode,uint32_t value,uint64_t gpu_fence) {
    pthread_mutex_lock(&nq_mu);
    if(mode==1) atomic_fetch_add_explicit((_Atomic uint32_t *)word,value,memory_order_release);
    else atomic_store_explicit((_Atomic uint32_t *)word,value,memory_order_release);
    atomic_thread_fence(memory_order_seq_cst);
    // Latch waits already reached: a subsequent signal must not erase a release.
    for(nq_queue *q=nq_queues;q;q=q->next) if(q->first && q->first->first) {
        nq_node *n=q->first->first;
        if(n->kind==NQ_EVENT && n->waiting && n->event==word && (gpu_fence ? gpu_fence>=n->event_predecessor : nq_event_pending(word)<=mtl_completed_fence()) && nq_predicate(atomic_load_explicit((_Atomic uint32_t *)word,memory_order_acquire),n->mode,n->value)) { n->event=NULL; n->wait_fence=gpu_fence; }
    }
    pthread_cond_broadcast(&nq_cv); pthread_mutex_unlock(&nq_mu);
}
void nvn_event_publish(volatile uint32_t *word,unsigned mode,uint32_t value) {
    if(nq_bypass_on()) {
        if(word) { if(mode==1) __atomic_fetch_add(word,value,__ATOMIC_SEQ_CST); else __atomic_store_n(word,value,__ATOMIC_SEQ_CST); }
        mtl_event_cpu_signal();
        return;
    }
    nq_event_publish(word,mode,value,0);
}
void nvn_event_publish_gpu(volatile uint32_t *word,unsigned mode,uint32_t value,uint64_t fence) { nq_event_publish(word,mode,value,fence); }
static void nq_snapshot_sync(nq_node *n,const sync_t *s) {
    n->wait_kind=s->fenced; n->wait_fence=s->fence;
    if(s->fenced==3) { n->receipt=(nq_receipt *)(uintptr_t)s->fence; n->receipt->refs++; }
}
static uint64_t nq_thread_cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }   // portable clock_gettime_nsec_np
typedef struct { uint64_t wall, cpu, instr, cycles, sys; } nq_cost;
static nq_cost nq_cost_begin(void) {
    nq_cost c={.wall=now_ns(),.cpu=nq_thread_cpu_ns(),.sys=thr_sys_ns()};
    thr_counts(&c.instr,&c.cycles); return c;
}
static void nq_cost_end(nq_cost c) {
    uint64_t dw=now_ns()-c.wall, dc=nq_thread_cpu_ns()-c.cpu, ins, cyc; thr_counts(&ins,&cyc);
    atomic_fetch_add(&g_nvn_ns,dw); atomic_fetch_add(&g_sub_wall_ns,dw); atomic_fetch_add(&g_cum_sub_wall_ns,dw);
    atomic_fetch_add(&g_sub_cpu_ns,dc); atomic_fetch_add(&g_cum_sub_cpu_ns,dc);
    atomic_fetch_add(&g_sub_instr,ins-c.instr); atomic_fetch_add(&g_cum_sub_instr,ins-c.instr);
    atomic_fetch_add(&g_cum_sub_cyc,cyc-c.cycles); atomic_fetch_add(&g_cum_sub_sys_ns,thr_sys_ns()-c.sys);
}
static void *nq_worker(void *unused) {
    (void)unused; plat_thread_set_name("NVN queue replay");
    plat_qos_set_self(PLAT_QOS_USER_INTERACTIVE);
    uint64_t frame=UINT64_MAX;
    for(;;) {
        pthread_mutex_lock(&nq_mu); nq_queue *q=NULL; nq_node *n=NULL; nq_job *j=NULL;
        for(;;) {
        scan_again:;
            int mapped_event_wait=0;
            for(q=nq_queues;q;q=q->next) {
                j=q->first; if(!j) continue; n=j->first;
                if(!n) { nq_publish(j->receipt,q->physical); q->first=j->next; if(!q->first) q->last=NULL; nq_put(j->receipt);
                    pthread_mutex_unlock(&nq_mu); pthread_mutex_lock(&g_sub_mu); void *pool=objc_autoreleasePoolPush(); NQ_JOB_FREE(j,q->physical); objc_autoreleasePoolPop(pool); pthread_mutex_unlock(&g_sub_mu); pthread_mutex_lock(&nq_mu); goto scan_again; }
                if(n->kind==NQ_EVENT && n->event) {
                    uint64_t predecessor=nq_event_pending(n->event);
                    if(!n->waiting) n->event_predecessor=predecessor;
                    // The queued GPU write satisfies the wait: the GPU runs this continuation after it (nq_event_write). Ocarina of Time waits on about 25 events a frame; each wait
                    // for the writer's completion left the GPU idle while the host encoded the next submission, 2 ms of its 14.5 ms frame, which its dynamic resolution read as work
                    nq_event_write *queued=predecessor>mtl_completed_fence() ? nq_event_write_of(n->event) : NULL;
                    // DM_NVN_EVENT_WRITER_FENCE=1 (live, default 0; nxnative 110868ee, PR #3276): the writer's fence goes with the wait (q->physical below), so a fence
                    // right behind it waits for the writer instead of reporting a stale value while the writer still runs on the GPU
                    if(queued && queued->exact && nq_predicate(queued->value,n->mode,n->value)) { const char *wf=getenv("DM_NVN_EVENT_WRITER_FENCE"); if(wf && *wf=='1') n->wait_fence=queued->fence; break; }
                    if(predecessor>mtl_completed_fence() || !nq_predicate(atomic_load_explicit((_Atomic uint32_t *)n->event,memory_order_acquire),n->mode,n->value)) { n->waiting=1; mapped_event_wait=1; continue; }
                }
                if(n->kind==NQ_SYNC) {
                    if(!n->wait_kind || (n->receipt && !n->receipt->published)) continue;
                    // Targets are immutable snapshots. One Metal queue orders an encoded producer before this continuation.
                }
                break;
            }
            if(q) break;
            // NVN events can also be changed by plain stores through mapped pool memory.
            // A bounded notification poll only while such a word is awaited complements API/callback wakes.
            if(mapped_event_wait) { struct timespec tick={0,1000000}; plat_cond_timedwait_rel(&nq_cv,&nq_mu,&tick); }
            else pthread_cond_wait(&nq_cv,&nq_mu);
        }
        j->first=n->next; if(!j->first) j->last=NULL;
        // Round-robin ready queues: a continually fed independent producer cannot starve another queue.
        if(q->next) { nq_queue **link=&nq_queues; while(*link!=q) link=&(*link)->next; *link=q->next; nq_queue *tail=nq_queues; while(tail->next) tail=tail->next; tail->next=q; q->next=NULL; }
        if(n->kind==NQ_SYNC || n->kind==NQ_EVENT) { uint64_t f=n->receipt?n->receipt->fence:n->wait_fence; if(f>q->physical) q->physical=f; }
        if(n->kind==NQ_FENCE) nq_publish(n->receipt,q->physical);
        pthread_mutex_unlock(&nq_mu);
        uint64_t fence=0, present=0;
        if(n->kind==NQ_COMMANDS || n->kind==NQ_PRESENT) {
            dm_host_mutex_lock(&g_sub_mu); void *pool=objc_autoreleasePoolPush();
            dm_host_work++; mtl_prepare(); dm_host_work--;
            gfx_enter(); nq_cost cost=nq_cost_begin();
            if(frame!=j->frame) { frame=j->frame; mtl_set_frame(frame); }
            mtl_queue_activate(q->serial); mtl_set_queue_origin_lower_left(q->origin);
            if(n->kind==NQ_COMMANDS) {
                uint64_t handle=(uintptr_t)n->bytes;
                nvn_cap_submit(1,&handle);
                mtl_sub_begin(); nvn_ft_poll(); mtl_sub_index(&handle,1);
                mtl_exec_rest(NULL,0); mtl_exec(n->bytes); fence=mtl_sub_commit();
            } else {
                nvn_cap_present(&n->texture,n->crop);
                present=mtl_present(&n->texture,n->period,n->crop); mtl_tex_unpin(n->texture.serial);
            }
            nq_cost_end(cost); gfx_leave(); objc_autoreleasePoolPop(pool); pthread_mutex_unlock(&g_sub_mu);
        }
        pthread_mutex_lock(&nq_mu); if(n->kind==NQ_PRESENT) { q->present=present; j->receipt->present=present; } if(fence) { q->physical=fence; if(n->event) nq_event_issued(n->event,fence,n->mode,n->value); } if(n->receipt) nq_put(n->receipt); NQ_BYTES_FREE(n->bytes,fence); free(n); pthread_cond_broadcast(&nq_cv); pthread_mutex_unlock(&nq_mu);
    }
    return NULL;
}
static void nq_start(void) { pthread_t t; if(pthread_create(&t,NULL,nq_worker,NULL)) die("NVN queue worker failed"); pthread_detach(t); }
static nq_node *nq_append(nq_job *j,unsigned kind) { nq_node *n=calloc(1,sizeof *n); if(!n) die("queue continuation allocation failed"); n->kind=kind; if(j->last) j->last->next=n; else j->first=n; j->last=n; return n; }
// The buffer at least doubles: growing by 4 KiB re-copied a frame's MBs of commands thousands of times on Android, whose allocator moves every large realloc
// (Donkey Kong Bananza: 37 % of the process's CPU in realloc's memmove / munmap on the game's present thread, ~10 fps at 3,300 draws; simpleperf 2026-11-10)
static void nq_bytes(nq_node *n,const void *bytes,size_t length) { if(n->length+length>n->capacity) { size_t want=n->length+length; n->capacity=((want>2*n->capacity?want:2*n->capacity)+4095)&~(size_t)4095; n->bytes=realloc(n->bytes,n->capacity); if(!n->bytes) die("queue commands allocation failed"); } memcpy(n->bytes+n->length,bytes,length); n->length+=length; }
static void nq_end(nq_job *j) { if(j->last && j->last->kind==NQ_COMMANDS && !j->last->closed) { op_hdr end={OP_END,8}; nq_bytes(j->last,&end,8); j->last->closed=1; } }
// DM_NQ_STAGE=<bytes> (live, default 0; 1 = 4 KiB windows, else the next power of two from 64). DKB with DM_NQ_OPSTAT (2026-11-15): the records' own time 16.4 -> 5.5 ms
// a frame with 4 KiB windows, but each of ~9,600 calls a frame to another place copied a whole page, so the submit got slower (25 -> 38 ms, 13 -> 10 fps); hence smaller windows: the game's command memory sits in its GPU memory pools, which on PowerVR are mapped without
// HOST_CACHED (the guest memory type is 0x7), so every 8-byte header and field read was an uncached load. Donkey Kong Bananza (Unterebene 100, ~29,000 records
// a frame, 2026-11-15, Perfetto sampling on 0x1004): nq_flatten's own loop 54 %, memcpy 17 %, cap_rec_fields 26 % of a ~34 ms submit. The page a record lies in is
// copied once (4 KiB, wide loads) into a cached buffer and read from there; a record that crosses a page is read in place. The copy is dropped at each submit,
// so commands written since the last one are read anew
static __thread struct { uintptr_t page; size_t len; int on; unsigned win; uint8_t buf[4096]; } nq_pg;   // page: the copy's start, len its bytes
static void nq_stage_reset(void) { const char *e=getenv("DM_NQ_STAGE"); int v=e && *e ? atoi(e) : 0; unsigned w=v==1 ? 4096 : 64; while(w<(unsigned)v && w<4096) w<<=1; nq_pg.on=v>0; nq_pg.win=w; nq_pg.page=0; }   // read at each submit: live through ctl.txt; 1 = 4 KiB, n = the next power of two from 64 to 4096
static inline const uint8_t *nq_src(const uint8_t *p,size_t len) {
    if(g_cmdsh_delta) return cmd_sh(p);   // DM_NVN_CMD_SHADOW: the records are in the cached mirror (nvn_cmdshadow.h), no window copy
    if(!nq_pg.on) return p;
    uintptr_t a=(uintptr_t)p;
    if(nq_pg.page && a>=nq_pg.page && a+len<=nq_pg.page+nq_pg.len) return nq_pg.buf+(a-nq_pg.page);
    size_t rest=((a|4095)+1)-a, n=nq_pg.win<len ? len : nq_pg.win; if(n>rest) n=rest;   // from the record on, the window (at least the record), not past its page (mapped as the record is)
    if(len>n) return p;   // a record across its page: read in place
    memcpy(nq_pg.buf,p,n); nq_pg.page=a; nq_pg.len=n;
    return nq_pg.buf;
}
// DM_NQ_OPSTAT=1 (live, read at each submit; diagnostic): the flatten's own time by command kind (copying the record and cap_rec_fields' snapshots), its records and
// bytes, and the OP_CALLs it follows; every ~10 s a line with the kinds that took the most, per frame. Under g_sub_mu, so plain counters
static int nq_os_on; static uint64_t nq_os_ns[OP_COUNT_], nq_os_n[OP_COUNT_], nq_os_b[OP_COUNT_], nq_os_calls, nq_os_t0, nq_os_f0;
static void nq_os_log(void) {
    uint64_t now = now_ns(), fr = dm_nvn_frame_count();
    if (!nq_os_t0) { nq_os_t0 = now; nq_os_f0 = fr; return; }
    if (now - nq_os_t0 < 10000000000ull || fr <= nq_os_f0) return;
    double nf = (double)(fr - nq_os_f0), tot = 0; for (int i = 0; i < OP_COUNT_; i++) tot += nq_os_ns[i];
    char b[1400]; size_t o = (size_t)snprintf(b, sizeof b, "nq opstat over %.0f frames, a frame: %.2f ms in records (copy + snapshots), %.0f calls followed; by kind (op: ms, records, KB):", nf, tot / 1e6 / nf, nq_os_calls / nf);
    for (int k = 0; k < 14 && o < sizeof b - 64; k++) {
        int m = -1; for (int i = 0; i < OP_COUNT_; i++) if (nq_os_ns[i] && (m < 0 || nq_os_ns[i] > nq_os_ns[m])) m = i;
        if (m < 0) break;
        o += (size_t)snprintf(b + o, sizeof b - o, " %d: %.2f ms %.0f %.0f;", m, nq_os_ns[m] / 1e6 / nf, nq_os_n[m] / nf, nq_os_b[m] / 1024.0 / nf);
        nq_os_ns[m] = 0;
    }
    LOG("%s", b);
    memset(nq_os_ns, 0, sizeof nq_os_ns); memset(nq_os_n, 0, sizeof nq_os_n); memset(nq_os_b, 0, sizeof nq_os_b); nq_os_calls = 0; nq_os_t0 = now; nq_os_f0 = fr;
}
// DM_NQ_STREAM=<records> (live, read at each submit; default 0 = off): a submission's flattened commands go to the replay in parts of that many records.
// At each cut the part is ended, enqueued as a job of its own, and g_sub_mu let go, so the queue worker (and behind it the Vulkan replay and the GPU) starts on it
// while this thread flattens the rest; before, the game's submitting thread held g_sub_mu for the whole submission (Donkey Kong Bananza: ~30-40 ms a frame on 0x1004)
// and recording waited for all of it. A cut is a node boundary like the one an OP_SIGNAL_EVENT makes; the snapshots pass from part to part and the last part's job frees them
typedef struct { queue_t *q; unsigned every, since; nq_cost cost; void *pool; } nq_stream;
static __thread nq_stream *nq_st;
static nq_job *nq_job_new(void) {
    nq_job *j=calloc(1,sizeof *j); if(!j) die("queue job allocation failed"); j->receipt=nq_new();
    j->objects.klen=16; j->frame=dm_nvn_frame_count(); return j;
}
static void nq_commit_job(queue_t *q,nq_job *j);
static void nq_cut(nq_job **jp) {   // g_sub_mu held on entry and on return
    nq_stream *st=nq_st; nq_end(*jp);
    // The snapshots (programs, textures) go on to the next part: a binding made in this part stays in use in the next ones, and a part's job is freed at its own
    // fence (crash 2026-11-15: nvn_deswizzle read a freed texture snapshot, SIGSEGV at 0x2, with parts that each owned theirs). The last part frees them all
    nq_job *next=nq_job_new(); next->owned=(*jp)->owned; next->objects=(*jp)->objects; (*jp)->owned=NULL; memset(&(*jp)->objects,0,sizeof (*jp)->objects);
    nq_cost_end(st->cost); objc_autoreleasePoolPop(st->pool); pthread_mutex_unlock(&g_sub_mu);
    nq_commit_job(st->q,*jp); *jp=next; st->since=0;
    dm_host_mutex_lock(&g_sub_mu); st->pool=objc_autoreleasePoolPush(); st->cost=nq_cost_begin();
}
static void nq_flatten(nq_job **jp,const uint8_t *p,unsigned depth) {
    if(depth>64) die("NVN command call nesting exceeds64");
    for(;;) {
        nq_job *j=*jp;
        op_hdr h; memcpy(&h,nq_src(p,8),8); if(h.size<8 || h.size&7) die("invalid NVN command size");
        const uint8_t *q=nq_src(p,h.size), *a=q+8;   // q: the record (the cached copy of its page, or in place)
        if(h.op==OP_END) return;
        if(h.op==OP_JUMP) { memcpy(&p,a,8); continue; }
        if(h.op==OP_CALL) { const uint8_t *called; memcpy(&called,a,8); nq_os_calls+=nq_os_on; nq_flatten(jp,called,depth+1); p+=h.size; continue; }
        if(h.op==OP_WAIT_EVENT || h.op==OP_WAIT_SYNC || h.op==OP_FENCE_SYNC) {
            nq_end(j); nq_node *n=nq_append(j,h.op==OP_WAIT_EVENT?NQ_EVENT:h.op==OP_WAIT_SYNC?NQ_SYNC:NQ_FENCE);
            if(h.op==OP_WAIT_EVENT) { memcpy(&n->event,a,8); memcpy(&n->mode,a+8,4); memcpy(&n->value,a+12,4); }
            else { memcpy(&n->sync_source,a,8); if(h.op==OP_FENCE_SYNC) n->receipt=nq_new(); }
        } else {
            nq_node *n=j->last; if(!n || n->kind!=NQ_COMMANDS || n->closed) n=nq_append(j,NQ_COMMANDS);
            uint64_t ot0=nq_os_on?now_ns():0;
            size_t offset=n->length; nq_bytes(n,q,h.size);
            if(!cap_rec_fields(h.op,n->bytes+offset+8,h.size,&nq_snapshot_ops,j)) die("queue snapshot: unknown command %u",h.op);
            if(nq_os_on && h.op<OP_COUNT_) { nq_os_ns[h.op]+=now_ns()-ot0; nq_os_n[h.op]++; nq_os_b[h.op]+=h.size; }
            if(h.op==OP_SIGNAL_EVENT) { memcpy(&n->event,a,8); memcpy(&n->mode,a+8,4); memcpy(&n->value,a+12,4); nq_end(j); nq_append(j,NQ_FENCE)->receipt=nq_new(); }
            else {
#ifdef __ANDROID__
                if(h.op==OP_REPORT_COUNTER && h.size>=24) {
                    uint64_t ct, ad; memcpy(&ct, a, 8); memcpy(&ad, a + 8, 8);
                    if(ct==NVN_COUNTER_TYPE_SAMPLES_PASSED && ad && vka_oq_immediate_sync()) {
                        uint64_t g=guest_ns(); if(!g) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); g=(uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec; }
                        uint64_t rec[2]={1, nvn_timestamp_from_ns(g)};
                        memcpy((void *)(uintptr_t)ad, rec, sizeof rec);
                    }
                }
#endif
                if(nq_st && nq_st->every && ++nq_st->since>=nq_st->every) nq_cut(jp);   // the record is copied and its snapshots taken: a part may end here
            }
        }
        p+=h.size;
    }
}
#ifdef __ANDROID__
// Android: the Vulkan replay reads the game's objects (textures, programs, pool memory) when it records a job, and the game may finalize them as soon as its
// submit returns. Recording later on this queue thread read freed objects (Captain Toad crashed in vkQueueSubmit opening its pause menu). So a submit or present
// waits under nq_mu until its job is recorded, unless the queue's head is an event or sync wait (that may need a later submit from this very thread)
// Only for Captain Toad by default (DM_NQ_WAIT_RECORDED=0/1 for any game): the wait serializes the game thread with recording, Donkey Kong Bananza's submit+present
// went from 3.5 to 39 ms a frame (15 → 12 fps at 3,500 draws) and BananaNative 0.1.5 without the wait plays it without crashing
static int nq_wait_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("DM_NQ_WAIT_RECORDED"); v = e && *e ? atoi(e) != 0 : DM_GAME_PROGRAM_ID == UINT64_C(0x01009BF0072D4000); }
    return v;
}
// DM_VK_WAIT_REC=1 (Android, live, default 0): wait outside nq_mu until vk-replay finishes recording this job's fence (not for the GPU).
// Closes the recording-lag gap where NQ_WAIT_RECORDED returned as soon as nq_worker pushed into vka_worker's FIFO.
static int vk_wait_rec_on(void) { const char *e = getenv("DM_VK_WAIT_REC"); return e && *e && atoi(e) != 0; }
int vka_worker_wait_recorded(uint64_t fence);
static uint64_t nq_wait_recorded(nq_queue *q, nq_receipt *r) {
    int wr = vk_wait_rec_on();
    if (!nq_wait_on() && !wr) return 0;
    r->refs++;
    for (;;) {
        if (r->published) break;
        nq_job *h = q->first; nq_node *n = h ? h->first : NULL;
        if (n && (n->kind == NQ_EVENT || n->kind == NQ_SYNC)) break;
        pthread_cond_wait(&nq_cv, &nq_mu);
    }
    uint64_t wf = wr && r->published ? r->fence : 0;
    nq_put(r);
    return wf;
}
static void nq_wait_worker_rec(uint64_t fence) {
    if (!fence) return;
    static _Atomic uint64_t rn, rwn, rns;
    uint64_t t0 = now_ns();
    (void)vka_worker_wait_recorded(fence);
    uint64_t dt = now_ns() - t0;
    uint64_t n = atomic_fetch_add(&rn, 1) + 1;
    if (dt >= 50000) atomic_fetch_add(&rwn, 1);
    atomic_fetch_add(&rns, dt);
    if (n % 300 == 0) {
        uint64_t wn = atomic_exchange(&rwn, 0), ns = atomic_exchange(&rns, 0);
        LOG("wait recorded (DM_VK_WAIT_REC): %.2f ms waited each (%llu of 300 waited)", ns / 1e6 / 300.0, (unsigned long long)wn);
    }
}
#define NQ_WAIT_RECORDED(q, r) nq_wait_recorded((q), (r))
#define NQ_WAIT_WORKER_REC(f) nq_wait_worker_rec((f))
#else
#define NQ_WAIT_RECORDED(q, r) ((uint64_t)0)
#define NQ_WAIT_WORKER_REC(f) ((void)(f))
#endif
static void nq_enqueue(nq_queue *q,nq_job *j) { if(q->last) q->last->next=j; else q->first=j; q->last=j; nq_put(q->tail); q->tail=j->receipt; q->tail->refs++; pthread_cond_broadcast(&nq_cv); }
void nvn_queue_submit(queue_t *q,int count,const uint64_t *handles) {
    if(nq_bypass_on()) {
        if(count<=0) return;
        dm_host_mutex_lock(&g_sub_mu); void *pool=objc_autoreleasePoolPush();
        dm_host_work++; mtl_prepare(); dm_host_work--;
        gfx_enter(); nq_cost cost=nq_cost_begin();
        mtl_set_frame(dm_nvn_frame_count());
        mtl_queue_activate(q->serial); mtl_set_queue_origin_lower_left(q->origin_ll);
        nvn_cap_submit(count,handles);
        mtl_sub_begin(); nvn_ft_poll(); mtl_sub_index(handles,count);
        mtl_exec_rest(NULL,0);
        for(int i=0;i<count;i++) mtl_exec((const uint8_t *)(uintptr_t)handles[i]);
        (void)mtl_sub_commit();
        nq_cost_end(cost); gfx_leave(); objc_autoreleasePoolPop(pool); pthread_mutex_unlock(&g_sub_mu);
        return;
    }
    pthread_once(&nq_once,nq_start); nq_job *j=nq_job_new();
    // No scheduler lock while copying descriptors or resolving shader libraries.
    dm_host_mutex_lock(&g_sub_mu); nq_stream st={.q=q};
    { const char *e=getenv("DM_NQ_STREAM"); st.every=e && *e ? (unsigned)atoi(e) : 0; }
    st.pool=objc_autoreleasePoolPush(); dm_host_work++; mtl_prepare(); dm_host_work--; st.cost=nq_cost_begin();
    { const char *e=getenv("DM_NQ_OPSTAT"); nq_os_on=e && *e && atoi(e)!=0; if(!nq_os_on) nq_os_t0=0; }
    nq_stage_reset(); nq_st=&st; for(int i=0;i<count;i++) nq_flatten(&j,(const uint8_t *)(uintptr_t)handles[i],0); nq_st=NULL; nq_end(j);
    if(nq_os_on) nq_os_log();
    nq_cost_end(st.cost); objc_autoreleasePoolPop(st.pool); pthread_mutex_unlock(&g_sub_mu);
    nq_commit_job(q,j);
}
// A flattened job (a whole submission, or a part of one: DM_NQ_STREAM) to its queue: syncs it signals or waits on are bound under nq_mu, then the worker may take it
static void nq_commit_job(queue_t *q,nq_job *j) {
    int waits=0; for(nq_node *node=j->first;node;node=node->next) waits|=node->kind==NQ_EVENT || node->kind==NQ_SYNC;
    nvn_cap_queue(q->serial,waits);
    pthread_mutex_lock(&nq_mu);
    for(nq_node *node=j->first;node;node=node->next) if(node->sync_source) {
        if(node->kind==NQ_FENCE) nq_set_sync((sync_t *)node->sync_source,node->receipt); else nq_snapshot_sync(node,node->sync_source);
        node->sync_source=NULL;
    }
    nq_queue *qq=nq_get(q); nq_enqueue(qq,j); uint64_t wf=NQ_WAIT_RECORDED(qq,j->receipt); pthread_mutex_unlock(&nq_mu); NQ_WAIT_WORKER_REC(wf);
}
// The window retains this logical receipt until it reacquires or finalizes that image.
// Only replay turns it into a physical display ticket; present never waits on the guest thread.
uint64_t nvn_queue_present(queue_t *q,const tex_t *t,double period,const int crop[4]) {
    if(nq_bypass_on()) {
        dm_host_mutex_lock(&g_sub_mu); void *pool=objc_autoreleasePoolPush();
        dm_host_work++; mtl_prepare(); dm_host_work--;
        gfx_enter(); nq_cost cost=nq_cost_begin();
        mtl_set_frame(dm_nvn_frame_count());
        mtl_queue_activate(q->serial); mtl_set_queue_origin_lower_left(q->origin_ll);
        nvn_cap_present(t,crop);
        uint64_t present=mtl_present(t,period,crop);
        nq_cost_end(cost); gfx_leave(); objc_autoreleasePoolPop(pool); pthread_mutex_unlock(&g_sub_mu);
        return present;
    }
    nvn_cap_queue(q->serial,0);
    pthread_once(&nq_once,nq_start); nq_job *j=calloc(1,sizeof *j); if(!j) die("queue present allocation failed");
    j->receipt=nq_new(); j->frame=dm_nvn_frame_count(); nq_node *n=nq_append(j,NQ_PRESENT);
    n->texture=*t; mtl_tex_pin(t->serial); n->period=period; if(crop) memcpy(n->crop,crop,sizeof n->crop);
    pthread_mutex_lock(&nq_mu); j->receipt->refs++; uint64_t ticket=(uintptr_t)j->receipt;
    nq_queue *qq=nq_get(q); nq_enqueue(qq,j); uint64_t wf=NQ_WAIT_RECORDED(qq,j->receipt); pthread_mutex_unlock(&nq_mu); NQ_WAIT_WORKER_REC(wf); return ticket;
}
void nvn_queue_present_release(uint64_t ticket) {
    if(!ticket || nq_bypass_on()) return; pthread_mutex_lock(&nq_mu); nq_put((nq_receipt *)(uintptr_t)ticket); pthread_mutex_unlock(&nq_mu);
}
void nvn_queue_present_wait(uint64_t ticket) {
    if(!ticket) return;
    if(nq_bypass_on()) { mtl_present_wait(ticket); return; }
    nq_receipt *r=(nq_receipt *)(uintptr_t)ticket;
    pthread_mutex_lock(&nq_mu); while(!r->published) pthread_cond_wait(&nq_cv,&nq_mu); uint64_t physical=r->present; pthread_mutex_unlock(&nq_mu);
    if(physical) mtl_present_wait(physical);
}
void nvn_queue_fence(queue_t *q,sync_t *s) {
    if(nq_bypass_on()) {
        (void)q;
        if(s->fenced==3) { pthread_mutex_lock(&nq_mu); nq_put((nq_receipt *)(uintptr_t)s->fence); pthread_mutex_unlock(&nq_mu); }
        s->fenced=1; s->fence=mtl_last_fence();
        return;
    }
    pthread_mutex_lock(&nq_mu); nq_queue *p=nq_get(q);
    if(p->tail) nq_set_sync(s,p->tail); else { if(s->fenced==3) nq_put((nq_receipt *)(uintptr_t)s->fence); s->fenced=1; s->fence=p->physical; }
    pthread_mutex_unlock(&nq_mu);
}
// DM_NVN_SYNCLOG=1 (live; diagnostic): the game's waits on a queue fence (nvnSyncWait, QueueFinish) by the fence's age in game frames (0: made this frame, 1: the frame
// before, 2+), split into the time until the replay had recorded the fenced job (its physical fence known) and the GPU wait after; the waiting threads with the most time.
// A line every ~5 s. Donkey Kong Bananza's heavy area (2026-11-16): ~25 ms a frame of fence waits in a 59 ms frame, the GPU idle 75-80 % of it: which fence the game waits on
// decides whether its signal can come earlier
static struct { uint64_t n[5], enc[5], gpu[5], t0; struct { char nm[17]; uint64_t ns; } th[8]; int nth; } nq_sw; static pthread_mutex_t nq_sw_mu=PTHREAD_MUTEX_INITIALIZER;
static int nq_sw_on(void) { const char *e=getenv("DM_NVN_SYNCLOG"); return e && *e && atoi(e)!=0; }
static void nq_sw_note(int age,uint64_t enc,uint64_t gpu) {
    int k=age==-2?4:age<0?3:age>2?2:age; char nm[17]=""; prctl(PR_GET_NAME,nm,0,0,0); nm[15]=0;
    pthread_mutex_lock(&nq_sw_mu);
    uint64_t now=now_ns(); if(!nq_sw.t0) nq_sw.t0=now;
    nq_sw.n[k]++; nq_sw.enc[k]+=enc; nq_sw.gpu[k]+=gpu;
    int i=0; while(i<nq_sw.nth && strcmp(nq_sw.th[i].nm,nm)) i++;
    if(i==nq_sw.nth && i<8) { snprintf(nq_sw.th[i].nm,sizeof nq_sw.th[i].nm,"%s",nm); nq_sw.th[i].ns=0; nq_sw.nth++; }
    if(i<nq_sw.nth) nq_sw.th[i].ns+=enc+gpu;
    if(now-nq_sw.t0>=5000000000ull) {
        double s5=(now-nq_sw.t0)/1e9; char tl[200]; size_t o=0; tl[0]=0;
        for(int j=0;j<nq_sw.nth && o<sizeof tl;j++) o+=(size_t)snprintf(tl+o,sizeof tl-o," '%s' %.1f ms/s;",nq_sw.th[j].nm,nq_sw.th[j].ns/1e6/s5);
        static const char *kn[5]={"this frame","the frame before","older","a physical fence","the swapchain acquire"};
        char kl[600]; size_t ko=0; kl[0]=0;
        for(int j=0;j<5;j++) if(nq_sw.n[j]) ko+=(size_t)snprintf(kl+ko,sizeof kl-ko," %s: %llu waits, %.1f ms/s until recorded + %.1f ms/s on the GPU;",kn[j],(unsigned long long)nq_sw.n[j],nq_sw.enc[j]/1e6/s5,nq_sw.gpu[j]/1e6/s5);
        LOG("sync waits over %.1f s (fence age in game frames, DM_NVN_SYNCLOG):%s by thread:%s",s5,kl,tl);
        memset(&nq_sw,0,sizeof nq_sw); nq_sw.t0=now;
    }
    pthread_mutex_unlock(&nq_sw_mu);
}
int nvn_sync_wait(const sync_t *s,uint64_t timeout) {
    if(nq_bypass_on() && s->fenced!=3) {
        if(!s->fenced) return 0;
        return (s->fenced==2 ? mtl_wait_acq : mtl_wait)(s->fence,timeout);
    }
    uint64_t start=now_ns(),fence=0; pthread_mutex_lock(&nq_mu);
    int64_t age=-1; if(s->fenced==3) age=(int64_t)dm_nvn_frame_count()-(int64_t)((nq_receipt *)(uintptr_t)s->fence)->frame;
    while(!nq_sync_encoded(s,&fence)) {
        uint64_t elapsed=now_ns()-start; if(timeout!=UINT64_MAX && elapsed>=timeout) { pthread_mutex_unlock(&nq_mu); return 0; }
        if(timeout==UINT64_MAX) pthread_cond_wait(&nq_cv,&nq_mu);
        else { uint64_t left=timeout-elapsed; struct timespec ts={(time_t)(left/1000000000ull),(long)(left%1000000000ull)}; plat_cond_timedwait_rel(&nq_cv,&nq_mu,&ts); }
    }
    pthread_mutex_unlock(&nq_mu); uint64_t elapsed=now_ns()-start;
    // DM_NVN_SYNC_EARLY=1 (live; default on for TotK, with DM_VK_UB_SNAP: cave 33-34 -> 41-43 fps, no flicker. DKB: off, its dot-dither fade flickers black, UB_SNAP, UB_HOT and DM_NVN_WB did not fix it, 2026-11-19): a wait on the frame before's fence waits for the one before it instead, so the game's next frame overlaps
    // the GPU by one frame. DKB waits ~15 ms a frame for the frame it just submitted, the GPU idle during its ~13 ms CPU: 23-25 -> 30 fps, picture checked (2026-11-19)
    { static _Atomic uint64_t prev; const char *e=getenv("DM_NVN_SYNC_EARLY");
      // DM_NVN_WB_AUTO=1 (live, default 0): DKB's recipe without switching by hand (2026-11-23: 21.5 -> 26.3-27.5 fps, DK and plants clean). With DM_NVN_SYNC_EARLY (which it turns on
      // unless that is set), the first 10 s after it is on learn the hot blocks (DM_NVN_WB=1, DM_NVN_WB_PROBE=1), then only GPU-written blocks hold writes and hot blocks bind
      // copies (DM_NVN_WB=4, DM_NVN_WB_COPY=1), a log line at each step. A set DM_NVN_WB wins; turned off or overridden, the next time it is on learns again.
      // DM_NVN_WB_AUTO=<n> with n > 1: all of it (DM_NVN_SYNC_EARLY too) waits n s after the first frame that sees it, so a value set at launch starts after the loading screen
      // (2026-11-24: on from launch it would overlap the loading; live after loading DKB 21.5 -> 28.5 fps, clean with DM_VK_SNAP_XSUB=0)
      const char *wa=getenv("DM_NVN_WB_AUTO"), *w=getenv("DM_NVN_WB"); long an=wa ? strtol(wa,NULL,10) : 0; int au=an>0 && !(w && *w); static _Atomic uint64_t au_t0, au_s; static _Atomic int au_ph;   // 1 learning, 2 copying
      if(au && an>1) { uint64_t t=now_ns(), z=0; atomic_compare_exchange_strong(&au_s,&z,t); if(t-atomic_load(&au_s)<(uint64_t)an*1000000000ull) au=0; }   // shortcut: the delay counts once per process, a later off/on starts at once
      if(!au && atomic_load_explicit(&au_ph,memory_order_relaxed) && atomic_exchange(&au_ph,0)) { atomic_store(&au_t0,0); nvn_dirty_wb_auto(0); LOG("write barrier auto (DM_NVN_WB_AUTO): off, DM_NVN_WB_COPY's copies of hot blocks stop"); }
      if(timeout && age==1 && (e && *e ? *e=='1' : au || DM_GAME_PROGRAM_ID==UINT64_C(0x0100F2C0115B6000))) { uint64_t f=atomic_exchange(&prev,fence); int ok=f && f<fence ? mtl_wait(f,timeout) : 1;
        unsigned apn=0;   // DM_NVN_WB_AUTO learning: every answer probes
        if(au) { uint64_t t=now_ns(), z=0; int ph=0; atomic_compare_exchange_strong(&au_t0,&z,t);
          if(atomic_compare_exchange_strong(&au_ph,&ph,1)) LOG("write barrier auto (DM_NVN_WB_AUTO): learning the hot blocks for 10 s (DM_NVN_WB=1, DM_NVN_WB_PROBE=1)");
          ph=1; if(t-atomic_load(&au_t0)>=10000000000ull && atomic_compare_exchange_strong(&au_ph,&ph,2))
            LOG("write barrier auto (DM_NVN_WB_AUTO): learnt %d hot blocks; now DM_NVN_WB=4 with DM_NVN_WB_COPY=1",nvn_dirty_wb_auto(1));
          if(atomic_load(&au_ph)==2) w="4"; else { w="1"; apn=1; } }
        // DM_NVN_EARLY_WB=1 (live, default 0): the early answer also waits for the frame before's last copy-back of a linear texture into guest memory (vka_tex_writeback), as the game reads it
        // on the CPU after this wait: DKB reads a 320x180 R16F texture (two in turn) and a 1x1 one each frame; read before the copy, it is two frames old (its dot-dither fade flickers black, 2026-11-22)
        const char *ew=getenv("DM_NVN_EARLY_WB"); if(ok && ew && *ew=='1') { uint64_t vka_wb_fence_in(uint64_t,uint64_t); uint64_t w=vka_wb_fence_in(f,fence);
          static uint64_t en,ewn,ens,epos; en++;
          if(w) { uint64_t w0=now_ns(); ok=mtl_wait(w,timeout); ens+=now_ns()-w0; ewn++; if(fence>f) epos+=(w-f)*100/(fence-f); }
          if(en>=300) { LOG("early answers (DM_NVN_EARLY_WB): %llu of %llu waited for a copy-back, %.2f ms each, at %llu %% of the frame's fences",(unsigned long long)ewn,(unsigned long long)en,ewn?ens/1e6/ewn:0.0,(unsigned long long)(ewn?epos/ewn:0)); en=ewn=ens=epos=0; } }
        // DM_NVN_EARLY_WAIT_SUB=k (live, default 0 = off): the early answer also waits for the k-th fence after the one before's (capped at the frame's last); stepping k finds the submission of the frame
        // before whose GPU work the game reads or rewrites after this wait (DKB's dot-dither fade, Ocarina's HUD glyphs, 2026-11-22). Every 300 answers a line with the wait and the frame's fence count
        const char *ws=getenv("DM_NVN_EARLY_WAIT_SUB"); unsigned long wk=ws && *ws ? strtoul(ws,NULL,0) : 0;
        if(ok && wk && f && fence>f) { static uint64_t sn,sns,sfn; uint64_t w=f+wk<fence ? f+wk : fence, w0=now_ns(); ok=mtl_wait(w,timeout); sns+=now_ns()-w0; sfn+=fence-f;
          if(++sn>=300) { LOG("early answers (DM_NVN_EARLY_WAIT_SUB=%lu): %.2f ms waited each, the frame before had %.1f fences on average",wk,sns/1e6/sn,(double)sfn/sn); sn=sns=sfn=0; } }
#ifdef __ANDROID__
        // DM_NVN_EARLY_WAIT_REC=1 (live, default 0): wait until vk-replay finishes recording frame N-1 (fence), not for the GPU,
        // before nvn_dirty_gw_arm / wb_arm so copies and the barrier cover all of frame N-1 before frame N overwrites guest memory
        { const char *er=getenv("DM_NVN_EARLY_WAIT_REC"); if(ok && er && *er=='1') { static uint64_t ern,erwn,erns; uint64_t w0=now_ns();
          ok=vka_worker_wait_recorded(fence); uint64_t dt=now_ns()-w0; ern++; if(dt>=50000) erwn++; erns+=dt;
          if(ern>=300) { LOG("early answers (DM_NVN_EARLY_WAIT_REC): %.2f ms waited each (%llu of %llu waited)",erns/1e6/ern,(unsigned long long)erwn,(unsigned long long)ern); ern=erwn=erns=0; } } }
#endif
        // DM_NVN_WB=1 (live, default 0): a write barrier holds the game's writes into memory the GPU still reads for fence (nvn_dirty.c "Write barrier"); DM_NVN_WB_PROBE (default 32): every n-th answer looks for new blocks
        // DM_NVN_WB=2: the GPU-write trap instead (the game's reads and writes into memory the frame before's submissions still write, nvn_dirty.c "GPU-write trap"); 3: both
        // 5: 1 and 4 together. With DM_NVN_WB_COPY=1 after DM_NVN_WB_AUTO learnt, the barrier then holds only hot blocks still read in place (vertex, index, storage data: copied
        // uniform ranges do not note a read), which WB=4 left open: DKB's map terrain, DK's head, plants flickered under 4 and not while WB=1 learnt (2026-11-24)
        if(ok && w && (*w=='2' || *w=='3' || *w=='4' || *w=='5')) { uint64_t vka_done(void), vka_sub_fence(uint64_t); nvn_dirty_gw_arm(f, vka_done, vka_sub_fence, *w=='4' || *w=='5'); }   // 4: the game's writes into blocks the frame before still writes wait for it (reads free)
        // DM_NVN_WB_CENSUS=1 (nvn_dirty.c): under WB=4 the barrier also covers every block read in place, writes counted, never waited for
        // DM_NVN_WB_RING=1 (live, default 0; =<KB>: the largest storage range copied, 1 = 1024): under WB=4 the same barrier marks the blocks written while read in place (probing
        // every answer for its first 10 s, then every 32nd), and the replay binds copies of marked ranges (vka_draw.c wb_copy: uniform, storage, vertex, index, indirect)
        { const char *ce=getenv("DM_NVN_WB_CENSUS"), *rg=getenv("DM_NVN_WB_RING"); int cs=ce && *ce=='1', ring=rg && *rg && *rg!='0'; static uint64_t ring_t0; static unsigned ring_k;
          if(!ring) ring_t0=0; else if(!ring_t0) { ring_t0=now_ns(); LOG("write barrier ring (DM_NVN_WB_RING): marking the blocks written while read in place, every answer for 10 s"); }
          if(w && *w=='4' && (cs || ring)) { uint64_t vka_done(void), vka_sub_fence(uint64_t); int pr=cs || now_ns()-ring_t0<10000000000ull || !(ring_k++ % 32); nvn_dirty_wb_arm(fence, pr, vka_done, vka_sub_fence); } }
        if(w && (*w=='1' || *w=='3' || *w=='5')) { static unsigned k; const char *pe=getenv("DM_NVN_WB_PROBE"); unsigned pn=apn ? apn : pe && *pe ? (unsigned)strtoul(pe,NULL,0) : 32;
          uint64_t vka_done(void), vka_sub_fence(uint64_t); nvn_dirty_wb_arm(fence, pn && !(k++ % pn), vka_done, vka_sub_fence); }
        return ok; } }
    if(!timeout || !nq_sw_on()) return mtl_wait(fence,timeout==UINT64_MAX?timeout:elapsed>=timeout?0:timeout-elapsed);
    uint64_t g0=now_ns(); int ok=mtl_wait(fence,timeout==UINT64_MAX?timeout:elapsed>=timeout?0:timeout-elapsed); uint64_t g=now_ns()-g0;
    if(elapsed+g>=200000) nq_sw_note((int)age,elapsed,g);
    return ok;
}
void nvn_queue_wait_sync(queue_t *q,const sync_t *s) {
    if(nq_bypass_on()) {
        if(s && s->fenced && s->fence) mtl_queue_wait_fence(q->serial,s->fence);
        return;
    }
    nvn_cap_queue(q->serial,1);
    pthread_once(&nq_once,nq_start); nq_job *j=calloc(1,sizeof *j); if(!j) die("queue wait allocation failed"); j->receipt=nq_new();
    pthread_mutex_lock(&nq_mu); nq_snapshot_sync(nq_append(j,NQ_SYNC),s); nq_enqueue(nq_get(q),j); pthread_mutex_unlock(&nq_mu);
}
void nvn_queue_finish(queue_t *q) {
    if(nq_bypass_on()) { (void)q; mtl_finish(); mtl_present_flush(); return; }
    sync_t s={0}; nvn_queue_fence(q,&s); nvn_sync_wait(&s,UINT64_MAX); nvn_sync_release(&s);
    pthread_mutex_lock(&nq_mu); uint64_t present=nq_get(q)->present; pthread_mutex_unlock(&nq_mu);
    if(present) mtl_present_wait(present);
}
void nvn_queue_forget(queue_t *q) {
    if(nq_bypass_on()) { nvn_queue_finish(q); return; }
    nvn_queue_finish(q); pthread_mutex_lock(&nq_mu); nq_queue **p=&nq_queues; while(*p && (*p)->serial!=q->serial) p=&(*p)->next; if(*p) { nq_queue *old=*p; *p=old->next; nq_put(old->tail); free(old); } pthread_mutex_unlock(&nq_mu);
}
