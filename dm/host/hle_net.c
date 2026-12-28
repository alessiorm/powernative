// Networking (out of scope: online play/friends/store/cloud saves): all hooked up as "network unavailable", the game takes the offline branch.
// Cuts: nifm reports no network; socket only hooks up Initialize (returns success, creates no session), the rest of socket/ssl/friends are hooked up as failures when they come into use,
// but for what needs no network on a console: eventfds and TCP between the game's own sockets on 127.0.0.1 (loopback, below).
#include "hle.h"
#include "hle_coop.h"
#include "hle_online.h"
#include <stdatomic.h>
#include <errno.h>
#include <pthread.h>
#include <time.h>

HLE_FORCE("_ZN2nn6socket10InitializeERKNS0_6ConfigE", "connects to the bsd socket service; offline, creates no session (cut)", Result, h_socket_Initialize, const void *cfg) { (void)cfg; return RES_OK; }
// SDK 21 (Star Fox) inlines nn::socket::Initialize(const Config &) into the game, and the service connection is this call
HLE_FORCE("_ZN2nn6socket8internal10InitializeEi", "connects to the bsd socket service; offline, creates no session (cut)", Result, h_socket_InitializeInternal, int n) { (void)n; return RES_OK; }
HLE_FORCE("_ZN2nn4nifm10InitializeEv", "connects to the nifm network management service; offline (cut)", Result, h_nifm_Initialize, void) { return RES_OK; }
// The request is asynchronous on Horizon: SubmitNetworkRequest only hands it to the nifm service, and IsNetworkRequestOnHold stays true until the service has evaluated it, so a query
// right after the submission finds it on hold. Pikmin 4 (Unreal Engine 4.26, main+0x203f3b0) relies on that: it starts its BCAT thread, whose Run (main+0x203f510) sets its status
// to 2, submits, waits while on hold and sets 6 (done, offline), and only then stores status 1 itself; answered at once, a thread that ran first finished before that store, the 1 stayed,
// and the boot state machine (main+0x1f2f764, state 7) waited for the status forever at the black loading screen (about 1 boot in 6, 3 in 4 with four at once). Pikmin 4 sleeps 10 ms
// between its queries, so a request that is on hold at the first query is all it needs.
// Each query is an IPC to the nifm service on Horizon, which evaluates the request as it serves them (offline, a rejection), so the request is on hold for the first query after
// the submission and settled at the next. The hold used to be 50 ms of host time: Hades' NetworkPollThread (main+0x27aaa0) polls with SleepThread(0) and cancels after 2,000
// queries, 2,000 IPCs on the Switch but 0.1 ms here, so it cancelled and submitted again forever (1.17 billion queries a minute, a host core). Its stamp, now_ns() | 1, also read
// as settled at once whenever the next query came within the same 42 ns clock tick (30% of Hades' submissions)
static _Atomic int g_nifm_hold;   // queries the pending request still answers "on hold" (0 = none, or settled)
HLE_FORCE("_ZN2nn4nifm20SubmitNetworkRequestEv", "offline: the request is on hold for the first query, then settles as unavailable", void, h_nifm_Submit, void) { atomic_store(&g_nifm_hold, 1); NET_TRACE("nifm::SubmitNetworkRequest"); }
HLE_FORCE("_ZN2nn4nifm20CancelNetworkRequestEv", "offline: drops the pending request", void, h_nifm_Cancel, void) { atomic_store(&g_nifm_hold, 0); NET_TRACE("nifm::CancelNetworkRequest"); }
HLE_FORCE("_ZN2nn4nifm22IsNetworkRequestOnHoldEv", "offline: on hold for the first query after the submission", int, h_nifm_OnHold, void) {
    int h = atomic_load(&g_nifm_hold);
    while (h > 0 && !atomic_compare_exchange_weak(&g_nifm_hold, &h, h - 1)) {}
    NET_TRACE("nifm::IsNetworkRequestOnHold -> %d", h > 0);
    return h > 0;
}
// DM_ONLINE=1 (hle.h dm_online): the network is available and has a private address; no socket works, so nothing leaves the host
HLE_FORCE("_ZN2nn4nifm18IsNetworkAvailableEv", "connection status for local Mystery Gift and in-host online services", int, h_nifm_Available, void) {
    int available = dm_bcat_local_gifts() || dm_online();
    NET_TRACE("nifm::IsNetworkAvailable -> %d", available);
    return available;
}
HLE_FORCE("_ZN2nn4nifm26HandleNetworkRequestResultEv", "result of an evaluated network request (older SDK)", Result, h_nifm_RequestResult, void) {
    Result result = (dm_bcat_local_gifts() || dm_online()) ? RES_OK : RES_FAIL;
    NET_TRACE("nifm::HandleNetworkRequestResult -> %#x", result);
    return result;
}
// Returns bool (`and w0, w0, #1`, Metroid Dread's sdk+0x336210): whether the system's network screen resolved the error
HLE_FORCE("_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", "offline: not resolved, shows no system network screen", unsigned, h_nifm_HandleErr, void) { return 0; }
HLE_FORCE("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", "offline: no IP (192.168.1.2 with DM_ONLINE=1)", Result, h_nifm_GetIp, uint32_t *a) {
    if (a) { static const uint8_t ip[4] = {192, 168, 1, 2}; if (dm_online()) memcpy(a, ip, 4); else *a = 0; }
    NET_TRACE("nifm::GetCurrentPrimaryIpAddress -> %s", dm_online() ? "192.168.1.2" : "fail");
    return dm_online() ? RES_OK : RES_FAIL;
}
HLE_FORCE("_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", "offline: fails (no proxy setting; DM_ONLINE=1: succeeds, proxy disabled)", Result, h_nifm_GetProxy, void *p) {
    // nn::nifm::ProxySetting (0xaa bytes): byte 0 = enabled. The game's HTTP layer (libcurl, main+0x1566948 / +0x1769210) reads a failure and a disabled proxy alike as no proxy; online, the call a console with a connection answers
    if (dm_online() && p) memset(p, 0, 0xaa);
    NET_TRACE("nifm::GetCurrentProxySetting -> %s", dm_online() ? "ok, disabled" : "fail");
    return dm_online() ? RES_OK : RES_FAIL;
}
// ---------- nsd server name resolution / pctl free communication: networking, out of scope ----------
// Offline, cut: fails. DM_ONLINE=1: succeeds with the name unchanged (nn::nsd::Fqdn: 256 bytes of text), as the service does for a name its setting file does not rename; the socket calls that follow still fail (hle_offline.c)
static Result nsd_resolve(const char *fn, void *out, const void *in) {
    NET_TRACE("nsd::%s \"%.80s\" -> %s", fn, in ? (const char *)in : "?", dm_online() ? "same name" : "fail");
    if (!dm_online() || !out || !in) return RES_FAIL;
    if (out != in) memcpy(out, in, 256);
    return RES_OK;
}
HLE_FORCE("_ZN2nn3nsd7ResolveEPNS0_4FqdnERKS1_", "server name resolution, networking out of scope; cut", Result, h_nsd_Resolve, void *out, const void *in) { return nsd_resolve("Resolve", out, in); }
HLE_FORCE("_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_", "server name resolution, networking out of scope; cut", Result, h_nsd_ResolveEx, void *out, const void *in) { return nsd_resolve("ResolveEx", out, in); }
HLE_FORCE("nnsslInitialize", "connects to the ssl service; the network library's global init needs it to succeed, offline creates no session (cut)", Result, h_ssl_Initialize, void) { return RES_OK; }
HLE_FORCE("nnsslFinalize", "pairs with nnsslInitialize (cut)", Result, h_ssl_Finalize, void) { return RES_OK; }

// ---------- socket: offline, all calls that contact the service return -1 in BSD convention, error code ENETDOWN ----------
// Not cut: Inet* / nnsocketInet* byte order and address text conversion (pure computation).
#define SK_ENETDOWN 50                  // Horizon sockets use FreeBSD error codes
static __thread int t_skerr = SK_ENETDOWN;
static int socket_error(int sk, int libc);
static int sk_fail(void) { return socket_error(SK_ENETDOWN, 100); }   // BSD ENETDOWN 50, guest libc ENETDOWN 100
void dm_sk_seterr(int e) { t_skerr = e; }
int dm_sk_geterr(void) { return t_skerr; }   // hle_coop.c: the co-op module's BSD errno
#define SKF(m, cname, ...) HLE_FORCE(m, "bsd socket service, offline: -1/ENETDOWN, but for the sockets the host serves itself (eventfds, loopback TCP; co-op, in-host services)", int, cname, __VA_ARGS__)
#define SK_CUT "bsd socket service, offline: fails, but on a socket the host serves itself (loopback TCP; co-op, in-host services)"
// Poll / Select with nothing to wait on: the host creates no socket to another machine, so a game's descriptors are often all -1, or it passes none. POSIX and Horizon's bsd service ignore negative
// descriptors and wait out the timeout, returning 0. Failing at once made Dark Souls Remastered's network thread ("NexusRevolution Socket", main+0x92c7c4) spin a core at 100%
// on Poll(fds, 0, 33 ms), 11,000 calls a second. An endless wait on nothing never returns on hardware; here it returns 0 after 100 ms: a thread in a host hook pauses for a garbage
// collector (IL2CPP's, hle_thread.c) only once the hook returns, and the caller can still see a shutdown
void dm_guest_sleep_ns(int64_t ns);
static int sk_idle(int64_t ms) { dm_guest_sleep_ns((ms < 0 ? 100 : ms) * 1000000); return 0; }

// ---------- eventfd: a local counter, not networking, so it is served offline as well ----------
// nn::socket::EventFd is Linux's eventfd on the bsd service: a 64-bit counter that write adds to and read takes (all of it, or 1 with the semaphore flag), readable while
// it is not zero. On a console it works with no network. gRPC (in Nintendo's online library, NPLN) wakes its poller through one: The Legend of Zelda: Ocarina of Time
// (0400486024DEC000) starts that library at boot, its poll engine's initializer (main+0x21f1280) found no wakeup fd while every socket call failed, no engine started and
// gRPC aborted (main+0x21f0c7c). Descriptors 512..575: below select's 1024 and in no other range of descriptors a game sees here (the C library's own 0..63, the co-op module's 256.., the loopback sockets' 576..639 below,
// the in-host services' 768..831). Flags as Horizon numbers them (gRPC passes 6:
// nonblocking + close-on-exec); fcntl's O_NONBLOCK, F_GETFL and F_SETFL are FreeBSD's. A failed read or write also sets the C library's errno, which gRPC reads
// (Linux numbers: EAGAIN 11, EINTR 4), beside the socket error code. seq: which eventfd a slot holds, so a call that waited sees its own was closed although the number is open again (EBADF)
enum { EFD_BASE = 512, EFD_MAX = 64, EFD_SEMAPHORE = 1, EFD_NONBLOCK = 4, SK_O_NONBLOCK = 4, SK_F_GETFD = 1, SK_F_SETFD = 2, SK_F_GETFL = 3, SK_F_SETFL = 4 };
enum { SK_EBADF = 9, SK_EAGAIN = 35, SK_EINVAL = 22, LIBC_EBADF = 9, LIBC_EAGAIN = 11, LIBC_EINVAL = 22 };
enum { SK_POLLIN = 1, SK_POLLOUT = 4, SK_POLLNVAL = 0x20, SK_POLLRDNORM = 0x40, SK_POLLWRNORM = 4 };
static struct { int used, nonblock, sem; uint32_t seq; uint64_t count; } g_efd[EFD_MAX];
static uint32_t g_efd_seq;
static pthread_mutex_t g_efd_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_efd_cv;   // broadcast on every change of a counter. Made in efd_attach: on Android for CLOCK_MONOTONIC, as hle_thread.c's waits (Android's wall clock is set while a game runs)
#ifdef __ANDROID__
#define EFD_CLOCK CLOCK_MONOTONIC
#else
#define EFD_CLOCK CLOCK_REALTIME   // Apple has no pthread_condattr_setclock
#endif
__attribute__((constructor)) static void efd_attach(void) {
    pthread_condattr_t a; pthread_condattr_init(&a);
#ifdef __ANDROID__
    pthread_condattr_setclock(&a, EFD_CLOCK);
#endif
    pthread_cond_init(&g_efd_cv, &a); pthread_condattr_destroy(&a);
}
// Every change of an eventfd or a loopback socket that a wait can be waiting for goes through here (bytes or a count in or out, a connection made, a shutdown, a close): the
// waiters are woken, and the count tells a wait that something did change from a wake-up for nothing. Only a call that changed something comes here: a write of 0 to an eventfd,
// a send or a read of no bytes, a peek and a shutdown of a side already shut succeed without it, or a stream of them would keep an endless Poll from its 100 ms return. Making a descriptor, Bind, Listen, Accept and F_SETFL do not: no wait is for them
// (Accept takes readiness away, and a blocked call sees O_NONBLOCK at its next look, 100 ms at most)
static uint64_t g_efd_changes;
static void efd_changed(void) { g_efd_changes++; pthread_cond_broadcast(&g_efd_cv); }
static int efd_range(int fd) { return fd >= EFD_BASE && fd < EFD_BASE + EFD_MAX; }   // an eventfd's number, open or not: asked before any arithmetic on fd and before the mutex is taken for it
static int efd_slot(int fd) { return efd_range(fd) && g_efd[fd - EFD_BASE].used ? fd - EFD_BASE : -1; }   // caller holds g_efd_mu
static int efd_same(int fd, uint32_t seq) { int i = efd_slot(fd); return i >= 0 && g_efd[i].seq == seq ? i : -1; }   // the slot again after a wait; -1 once that eventfd was closed
static int socket_error(int sk, int libc) {   // -1 with the socket error code and the guest's errno
    static _Thread_local int *(*loc)(void);
    t_skerr = sk;
    if (!loc) loc = guest_sym("__errno_location");
    if (loc) *loc() = libc;
    return -1;
}
int dm_sk_err(int sk, int libc) { return socket_error(sk, libc); }   // hle_online.c
// Waits for a change of any counter or loopback socket, ns at most and never more than 100 ms (< 0: 100 ms); 0 when that time passed with none. It returns on any change, early as well: the
// caller checks what it waits for again, and a caller with a timeout keeps its own deadline (sk_poll_snap). Caller holds g_efd_mu
static int efd_wait(int64_t ns) {
    struct timespec ts; clock_gettime(EFD_CLOCK, &ts);
    ns = ts.tv_nsec + (ns < 0 || ns > 100000000 ? 100000000 : ns);
    ts.tv_sec += ns / 1000000000; ts.tv_nsec = ns % 1000000000;
    return pthread_cond_timedwait(&g_efd_cv, &g_efd_mu, &ts) != ETIMEDOUT;
}
static int64_t efd_now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000000000ll + ts.tv_nsec; }
static int efd_close(int fd) {   // 1 when fd was an eventfd (now closed)
    if (!efd_range(fd)) return 0;
    pthread_mutex_lock(&g_efd_mu); int i = efd_slot(fd); if (i >= 0) { g_efd[i].used = 0; efd_changed(); } pthread_mutex_unlock(&g_efd_mu);   // (a poll that lists it is told now: POLLNVAL)
    return i >= 0;
}
static int efd_fcntl(int fd, int cmd, long arg, int *out) {   // 1 when fd was an eventfd (*out: the result)
    if (!efd_range(fd)) return 0;
    pthread_mutex_lock(&g_efd_mu); int i = efd_slot(fd);
    if (i >= 0) {
        if (cmd == SK_F_GETFL) *out = g_efd[i].nonblock ? SK_O_NONBLOCK : 0;
        else if (cmd == SK_F_SETFL) { g_efd[i].nonblock = (arg & SK_O_NONBLOCK) != 0; *out = 0; }
        else if (cmd == SK_F_GETFD || cmd == SK_F_SETFD) *out = 0;   // close-on-exec: no exec here
        else *out = socket_error(SK_EINVAL, LIBC_EINVAL);
    }
    pthread_mutex_unlock(&g_efd_mu); return i >= 0;
}
HLE_FORCE("_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE", "eventfd: a local counter (no network needed)", int, h_sk_EventFd, uint64_t v, int f) {
    pthread_mutex_lock(&g_efd_mu); int i = 0;
    while (i < EFD_MAX && g_efd[i].used) i++;
    if (i < EFD_MAX) { g_efd[i].used = 1; g_efd[i].seq = g_efd_seq++; g_efd[i].count = v; g_efd[i].nonblock = (f & EFD_NONBLOCK) != 0; g_efd[i].sem = (f & EFD_SEMAPHORE) != 0; }
    pthread_mutex_unlock(&g_efd_mu);
    if (i == EFD_MAX) { LOG("[RED] eventfd: more than %d open", EFD_MAX); return socket_error(24, 24); }   // EMFILE
    { static _Atomic int once; if (!atomic_exchange(&once, 1)) LOG("eventfd: served by the host (first: descriptor %d, flags %#x)", EFD_BASE + i, f); }
    return EFD_BASE + i;
}
// A read or a write of an eventfd: 0, -1 when it would block (EAGAIN), -2 once it was closed under the wait, -3 when the number was no open eventfd at the call, -4 for a value that
// cannot be added (EINVAL), -5 for a read with nowhere to put the count (EFAULT: nothing is taken). One look at the
// descriptor, under the mutex, decides all of it: the C library's read and write below ask nothing beforehand that a close in between could make untrue
static int efd_read(int fd, uint64_t *v) {
    pthread_mutex_lock(&g_efd_mu); int i = efd_slot(fd), r = i < 0 ? -3 : 0; uint32_t seq = i >= 0 ? g_efd[i].seq : 0;
    if (!r && !v) { pthread_mutex_unlock(&g_efd_mu); return -5; }
    while (i >= 0 && !g_efd[i].count && !g_efd[i].nonblock) { efd_wait(-1); i = efd_same(fd, seq); }
    if (!r) r = i < 0 ? -2 : !g_efd[i].count ? -1 : 0;
    if (!r) { uint64_t take = g_efd[i].sem ? 1 : g_efd[i].count; g_efd[i].count -= take; *v = take; efd_changed(); }
    pthread_mutex_unlock(&g_efd_mu);
    return r;
}
static int efd_write(int fd, uint64_t v) {
    pthread_mutex_lock(&g_efd_mu); int i = efd_slot(fd), r = i < 0 ? -3 : 0; uint32_t seq = i >= 0 ? g_efd[i].seq : 0;
    if (v == UINT64_MAX) { pthread_mutex_unlock(&g_efd_mu); return r ? r : -4; }
    while (i >= 0 && g_efd[i].count > UINT64_MAX - 1 - v && !g_efd[i].nonblock) { efd_wait(-1); i = efd_same(fd, seq); }
    if (!r) r = i < 0 ? -2 : g_efd[i].count > UINT64_MAX - 1 - v ? -1 : 0;
    if (!r && v) { g_efd[i].count += v; efd_changed(); }   // (a write of 0 succeeds and changes nothing: no waiter is told, no idle time starts again)
    pthread_mutex_unlock(&g_efd_mu);
    return r;
}
static int efd_result(int r) { return !r ? 0 : r == -1 ? socket_error(SK_EAGAIN, LIBC_EAGAIN) : r == -4 ? socket_error(SK_EINVAL, LIBC_EINVAL) : r == -5 ? socket_error(14, 14) : socket_error(SK_EBADF, LIBC_EBADF); }
HLE_FORCE("_ZN2nn6socket11EventFdReadEiPm", "eventfd: takes the counter (or 1 with the semaphore flag)", int, h_sk_EventFdRead, int fd, uint64_t *v) { return efd_result(efd_read(fd, v)); }
HLE_FORCE("_ZN2nn6socket12EventFdWriteEim", "eventfd: adds to the counter", int, h_sk_EventFdWrite, int fd, uint64_t v) { int r = efd_write(fd, v); return efd_result(r == -3 && v == UINT64_MAX ? -4 : r); }

typedef struct { int32_t fd; int16_t events, revents; } sk_pollfd;
static int efd_ready(int i, int ev) {   // the poll events an eventfd has now. Caller holds g_efd_mu
    return (ev & (SK_POLLIN | SK_POLLRDNORM) & (g_efd[i].count ? ~0 : 0)) | (ev & (SK_POLLOUT | SK_POLLWRNORM) & (g_efd[i].count < UINT64_MAX - 1 ? ~0 : 0));
}
// ---------- loopback: TCP between two sockets of the game, a local matter as the eventfd, so it is served offline as well ----------
// A console with no network still connects a stream socket to 127.0.0.1: nothing leaves it. libuv builds each loop's wake-up that way where it has no socketpair (Star Fox, main+0xbe32700:
// two sockets, bind to 127.0.0.1 port 0, listen, getsockname, connect, accept, close the listener) and its loop is unusable when one step fails. So an AF_INET stream socket is a descriptor
// here (576..639, below select's 1024 as the eventfds) that binds to, listens on and connects to 127.0.0.1 alone: any other address gets the offline answer, ENETDOWN, as every other kind
// of socket still does when it is made. So a TCP socket meant for another machine is now made and fails one call later, at Connect or Bind, with that same
// answer; one a game never closes holds its slot, and with 64 in use (a connection waiting for its accept is one) the next is EMFILE. No other descriptor of this host is in that range
// (see the eventfds'), so a call on a number of it that is not open is the loopback's to answer, EBADF, not the offline answer. With the in-host services or a co-op node on, Socket is theirs and none is made here. Bytes written at one end are read at the other in order, LO_BUF of them waiting at most. The table is the eventfds' (g_efd_mu, g_efd_cv), so a
// poll wakes on either. O_NONBLOCK is taken in both numberings (FreeBSD's 4, the C library's 0x800) and read back as it was set; so are Socket's type flags (SOCK_NONBLOCK and SOCK_CLOEXEC:
// FreeBSD's 0x20000000 and 0x10000000, the C library's 0x800 and 0x80000). What is not as on BSD: docs/reference/services.md "Loopback sockets served offline"
enum { LO_BASE = 576, LO_MAX = 64, LO_BUF = 65536, LO_PORT = 49152, LO_NONBLOCK = SK_O_NONBLOCK | 0x800 };
enum { LO_FREE, LO_NEW, LO_LISTEN, LO_OPEN };
enum { SK_AF_INET = 2, SK_SOCK_STREAM = 1, SK_IPPROTO_TCP = 6, SK_SOCK_NONBLOCK = 0x20000000, SK_SOCK_CLOEXEC = 0x10000000, LIBC_SOCK_NONBLOCK = 0x800, LIBC_SOCK_CLOEXEC = 0x80000 };
enum { SK_MSG_PEEK = 2, SK_MSG_DONTWAIT = 0x80, SK_SOL_SOCKET = 0xffff, SK_SO_ACCEPTCONN = 2, SK_SO_TYPE = 0x1008, SK_POLLHUP = 0x10 };
#define LO_ADDR 0x0100007fu   // 127.0.0.1 in network order (little-endian host)
typedef struct { uint8_t len, family; uint16_t port; uint32_t addr; uint8_t zero[8]; } sk_addr_in;   // BSD sockaddr_in: port and address in network order
// peer: the other end's slot, -1 with none (not connected, or it closed). from: the listener's slot + 1 while the connection waits for its accept, in the order of seq: until then its
// number is no descriptor of the game's (lo_slot), which could else guess it and use or close the connection before Accept hands it out. acc: a listener made it: its port is the
// listener's and holds no Bind back. pport: the other end's port, kept when that end is gone (GetPeerName).
// seq: the order sockets were made in, so also which socket a slot holds: a call that waited sees its own was closed although the number is open again (lo_wait).
// eof: the other end closed or shut its writing down. shut: this end shut its own. shutrd: this end shut its reading: it reads 0 and what the other end sends is dropped, as FreeBSD's TCP
// does (that end is not told: its sends succeed). buf: what the other end wrote, a ring of LO_BUF starting at `at`
typedef struct { int state, nonblock, peer, from, acc, eof, shut, shutrd; uint16_t port, pport; uint32_t seq, at, len; uint8_t *buf; } lo_sock;
static lo_sock g_lo[LO_MAX];
static uint32_t g_lo_seq;
static _Atomic int g_lo_on;
int dm_lo_on(void) { return atomic_load(&g_lo_on); }   // a loopback socket was made: from then on GetLastErrno reads the error kept here (hle_offline.c)
int dm_lo_fd(int fd) { return fd >= LO_BASE && fd < LO_BASE + LO_MAX; }   // fd is in the loopback sockets' range: the call is theirs, open or not (EBADF)
static int lo_slot(int fd) { return dm_lo_fd(fd) && g_lo[fd - LO_BASE].state && !g_lo[fd - LO_BASE].from ? fd - LO_BASE : -1; }   // an open socket of the game's. Caller holds g_efd_mu, as for every lo_ function
static int lo_new(int state) {
    for (int i = 0; i < LO_MAX; i++) if (!g_lo[i].state) { g_lo[i] = (lo_sock){.state = state, .peer = -1, .seq = g_lo_seq++}; return i; }
    return -1;
}
static int lo_wait(int fd, uint32_t seq) { efd_wait(-1); int i = lo_slot(fd); return i >= 0 && g_lo[i].seq == seq; }   // a blocking call's wait; 0 once its socket was closed, whatever has that number now
static int lo_fail(int sk, int libc) { pthread_mutex_unlock(&g_efd_mu); return socket_error(sk, libc); }   // unlocks, then -1 with both error codes
// bound: by a socket bound to it only (Bind's question), not by a connection a listener made, which keeps that port after the listener is closed: a new listener binds to it then,
// as one that sets SO_REUSEADDR does on BSD (SetSockOpt keeps nothing, so every socket is taken to have set it)
static int lo_port_used(uint16_t port, int bound) { for (int i = 0; i < LO_MAX; i++) if (g_lo[i].state && g_lo[i].port == port && !(bound && g_lo[i].acc)) return 1; return 0; }
static void lo_port(int i) { if (g_lo[i].port) return; uint16_t p = LO_PORT; while (lo_port_used(p, 0)) p++; g_lo[i].port = p; }
// Bind's and Connect's address: 0 for 127.0.0.1 (*port: in host order). Else it unlocks and fails (-1): as BSD does for what is no IPv4 address, and with the offline answer for every
// other host, 0.0.0.0 (every interface) and the rest of 127/8 included
static int lo_addr(const void *addr, unsigned n, uint16_t *port) {
    sk_addr_in a;
    if (!addr) return lo_fail(14, 14);   // EFAULT
    if (n < sizeof a) return lo_fail(SK_EINVAL, LIBC_EINVAL);
    memcpy(&a, addr, sizeof a); *port = (uint16_t)(a.port << 8 | a.port >> 8);
    if (a.family != SK_AF_INET) return lo_fail(47, 97);   // EAFNOSUPPORT
    return a.addr == LO_ADDR ? 0 : lo_fail(SK_ENETDOWN, 100);
}
static int lo_queued(int listener) {   // the oldest connection waiting for this listener's accept, or -1
    int best = -1;
    for (int i = 0; i < LO_MAX; i++) if (g_lo[i].state && g_lo[i].from == listener + 1 && (best < 0 || (int32_t)(g_lo[i].seq - g_lo[best].seq) < 0)) best = i;
    return best;
}
// The poll events a loopback socket has now, as FreeBSD's sopoll gives them: a listener is readable with a connection to accept and never writable, a socket not connected yet is neither.
// A connected one is readable with bytes or when no more can come (norecv), writable when a write would not wait, which is also when it fails at once (nosend), and hung up
// (POLLHUP, asked for or not) once both hold
static int lo_ready(int i, int ev) {
    lo_sock *s = &g_lo[i];
    if (s->state != LO_OPEN) return s->state == LO_LISTEN && lo_queued(i) >= 0 ? ev & (SK_POLLIN | SK_POLLRDNORM) : 0;
    int norecv = s->eof || s->shutrd, nosend = s->shut || s->peer < 0;
    int in = s->len || norecv, out = nosend || g_lo[s->peer].len < LO_BUF;   // (an end that shut its reading keeps nothing, so there is room)
    return (ev & (SK_POLLIN | SK_POLLRDNORM) & (in ? ~0 : 0)) | (ev & (SK_POLLOUT | SK_POLLWRNORM) & (out ? ~0 : 0)) | (norecv && nosend ? SK_POLLHUP : 0);
}
// The poll events one of the host's own descriptors has now, 0 for any other
static int own_ready(int fd, int ev) { int k = efd_slot(fd); if (k >= 0) return efd_ready(k, ev); k = lo_slot(fd); return k >= 0 ? lo_ready(k, ev) : 0; }
static void lo_drop(int i) {
    if (g_lo[i].peer >= 0) { g_lo[g_lo[i].peer].peer = -1; g_lo[g_lo[i].peer].eof = 1; }
    free(g_lo[i].buf); g_lo[i] = (lo_sock){0};
}
static int lo_close(int fd) {   // 1 when fd was an open loopback socket (now closed); a listener takes the connections nobody accepted with it
    pthread_mutex_lock(&g_efd_mu); int i = lo_slot(fd);
    if (i >= 0) {
        if (g_lo[i].state == LO_LISTEN) for (int j = 0; j < LO_MAX; j++) if (g_lo[j].state && g_lo[j].from == i + 1) lo_drop(j);
        lo_drop(i); efd_changed();
    }
    pthread_mutex_unlock(&g_efd_mu); return i >= 0;
}
// An AF_INET stream socket of TCP (or protocol 0, a stream's default), its type exactly SOCK_STREAM with or without the flags above; -2 for any other kind (the caller's offline answer)
int dm_lo_socket(int family, int type, int protocol) {
    if (family != SK_AF_INET || (type & ~(SK_SOCK_NONBLOCK | SK_SOCK_CLOEXEC | LIBC_SOCK_NONBLOCK | LIBC_SOCK_CLOEXEC)) != SK_SOCK_STREAM || (protocol && protocol != SK_IPPROTO_TCP)) return -2;
    pthread_mutex_lock(&g_efd_mu); int i = lo_new(LO_NEW);
    if (i >= 0) g_lo[i].nonblock = type & SK_SOCK_NONBLOCK ? SK_O_NONBLOCK : type & LIBC_SOCK_NONBLOCK;
    pthread_mutex_unlock(&g_efd_mu);
    if (i < 0) { LOG("[RED] loopback: more than %d sockets open", LO_MAX); return socket_error(24, 24); }   // EMFILE
    if (!atomic_exchange(&g_lo_on, 1)) LOG("loopback: stream sockets on 127.0.0.1 are served by the host (first: descriptor %d)", LO_BASE + i);
    NET_TRACE("socket::Socket(TCP, type %#x) -> %d (loopback)", type, LO_BASE + i);
    return LO_BASE + i;
}
int dm_lo_bind(int fd, const void *addr, unsigned n) {   // the descriptor is checked before the address, as on BSD (so in Connect)
    uint16_t port; pthread_mutex_lock(&g_efd_mu); int i = lo_slot(fd);
    if (i < 0) return lo_fail(SK_EBADF, LIBC_EBADF);
    if (lo_addr(addr, n, &port)) return -1;
    if (g_lo[i].state != LO_NEW || g_lo[i].port) return lo_fail(SK_EINVAL, LIBC_EINVAL);
    if (port && lo_port_used(port, 1)) return lo_fail(48, 98);   // EADDRINUSE
    if (port) g_lo[i].port = port; else lo_port(i);
    NET_TRACE("socket::Bind(%d, 127.0.0.1:%d) -> port %d", fd, port, g_lo[i].port);
    pthread_mutex_unlock(&g_efd_mu); return 0;
}
int dm_lo_listen(int fd) {   // an unbound one would listen on every interface: the offline answer
    pthread_mutex_lock(&g_efd_mu); int i = lo_slot(fd);
    if (i < 0) return lo_fail(SK_EBADF, LIBC_EBADF);
    if (g_lo[i].state == LO_OPEN) return lo_fail(SK_EINVAL, LIBC_EINVAL);
    if (!g_lo[i].port) { pthread_mutex_unlock(&g_efd_mu); return sk_fail(); }
    g_lo[i].state = LO_LISTEN;
    pthread_mutex_unlock(&g_efd_mu); return 0;
}
// The connection is whole at once, as one over loopback is in practice: the listener's end is made here and waits for accept with what is written to it meanwhile
int dm_lo_connect(int fd, const void *addr, unsigned n) {
    uint16_t port; pthread_mutex_lock(&g_efd_mu); int i = lo_slot(fd), l = -1;
    if (i < 0) return lo_fail(SK_EBADF, LIBC_EBADF);
    if (lo_addr(addr, n, &port)) return -1;
    if (g_lo[i].state != LO_NEW) return g_lo[i].state == LO_OPEN ? lo_fail(56, 106) : lo_fail(45, 95);   // EISCONN; a listener: EOPNOTSUPP, as FreeBSD (Linux says EISCONN)
    for (int k = 0; k < LO_MAX; k++) if (g_lo[k].state == LO_LISTEN && g_lo[k].port == port) l = k;
    if (l < 0) return lo_fail(61, 111);   // ECONNREFUSED
    int j = lo_new(LO_OPEN); uint8_t *a = malloc(LO_BUF), *b = malloc(LO_BUF);
    if (j < 0 || !a || !b) { if (j >= 0) g_lo[j].state = LO_FREE; free(a); free(b); return lo_fail(55, 105); }   // ENOBUFS
    lo_port(i);
    g_lo[i].state = LO_OPEN; g_lo[i].peer = j; g_lo[i].buf = a; g_lo[i].pport = port;
    g_lo[j].peer = i; g_lo[j].buf = b; g_lo[j].port = port; g_lo[j].pport = g_lo[i].port; g_lo[j].acc = 1; g_lo[j].from = l + 1;
    efd_changed();
    NET_TRACE("socket::Connect(%d, 127.0.0.1:%d) -> connected, its other end is %d", fd, port, LO_BASE + j);
    pthread_mutex_unlock(&g_efd_mu); return 0;
}
static void lo_name(uint16_t port, void *addr, unsigned *len) {   // a socket's address: 127.0.0.1 and its port once it has one. No more than *len bytes are written; *len is the address's size
    sk_addr_in a = {sizeof a, SK_AF_INET, 0, 0, {0}};
    if (port) { a.port = (uint16_t)(port << 8 | port >> 8); a.addr = LO_ADDR; }
    if (addr && len) { memcpy(addr, &a, *len < sizeof a ? *len : sizeof a); *len = sizeof a; }
}
int dm_lo_accept(int fd, void *addr, unsigned *len) {
    pthread_mutex_lock(&g_efd_mu);
    for (;;) {
        int i = lo_slot(fd), j;
        if (i < 0) return lo_fail(SK_EBADF, LIBC_EBADF);
        if (g_lo[i].state != LO_LISTEN) return lo_fail(SK_EINVAL, LIBC_EINVAL);
        if ((j = lo_queued(i)) >= 0) {   // the listener's O_NONBLOCK at this moment is the new socket's, as FreeBSD's accept hands it on
            g_lo[j].from = 0; g_lo[j].nonblock = g_lo[i].nonblock; lo_name(g_lo[j].pport, addr, len);
            pthread_mutex_unlock(&g_efd_mu); return LO_BASE + j;
        }
        if (g_lo[i].nonblock) return lo_fail(SK_EAGAIN, LIBC_EAGAIN);
        if (!lo_wait(fd, g_lo[i].seq)) return lo_fail(SK_EBADF, LIBC_EBADF);
    }
}
int dm_lo_name(int fd, int peer, void *addr, unsigned *len) {
    pthread_mutex_lock(&g_efd_mu); int i = lo_slot(fd);
    if (i < 0) return lo_fail(SK_EBADF, LIBC_EBADF);
    if (peer && g_lo[i].state != LO_OPEN) return lo_fail(57, 107);   // ENOTCONN. A connection whose other end is gone still names it, as on BSD
    lo_name(peer ? g_lo[i].pport : g_lo[i].port, addr, len);
    pthread_mutex_unlock(&g_efd_mu); return 0;
}
// One call's socket. lo_mine gives its slot while fd is still the socket the call first found there, -1 once that one was closed, also when the number is open again:
// a call of several steps (a wait, the vectors of a SendMsg) must not go on with whatever took the number. The cores below run with g_efd_mu held and give -1 with the two error codes in e.
typedef struct { uint32_t seq; int set; } lo_own;
static int lo_mine(int fd, lo_own *o) { int i = lo_slot(fd); if (i < 0 || (o->set && g_lo[i].seq != o->seq)) return -1; o->seq = g_lo[i].seq; o->set = 1; return i; }
#define LO_E(sk, libc) (e[0] = (sk), e[1] = (libc), -1L)
static long lo_recv_l(int fd, lo_own *o, void *buf, unsigned long n, int flags, int e[2]) {
    for (;;) {
        int i = lo_mine(fd, o);
        if (i < 0) return LO_E(SK_EBADF, LIBC_EBADF);
        lo_sock *s = &g_lo[i];
        if (s->state != LO_OPEN) return LO_E(57, 107);   // ENOTCONN
        if (!buf && n) return LO_E(14, 14);   // EFAULT, before anything is taken
        if (s->len || s->eof || s->shutrd || !n) {
            unsigned long k = n < s->len ? n : s->len, first = k < LO_BUF - s->at ? k : LO_BUF - s->at;
            if (k) { memcpy(buf, s->buf + s->at, first); memcpy((uint8_t *)buf + first, s->buf, k - first); }
            if (!(flags & SK_MSG_PEEK)) { s->at = (uint32_t)((s->at + k) % LO_BUF); s->len -= (uint32_t)k; if (k) efd_changed(); }
            NET_TRACE("socket::Recv(%d, %lu bytes, flags %#x) -> %lu (loopback)", fd, n, flags, k);
            return (long)k;   // 0: the other end is gone and nothing is left, or this end shut its reading
        }
        if (s->nonblock || (flags & SK_MSG_DONTWAIT)) return LO_E(SK_EAGAIN, LIBC_EAGAIN);
        efd_wait(-1);
    }
}
#define LO_LEN_MAX ((uint64_t)INT64_MAX)   // the longest send: its result is the count, and a longer one read as an error (BSD: EINVAL)
static long lo_send_l(int fd, lo_own *o, const void *buf, unsigned long n, int flags, int e[2]) {   // all of it, waiting for room; what fits when the socket does not block
    if (n > LO_LEN_MAX) return LO_E(SK_EINVAL, LIBC_EINVAL);
    for (unsigned long done = 0;;) {
        int i = lo_mine(fd, o);
        if (i < 0) return done ? (long)done : LO_E(SK_EBADF, LIBC_EBADF);
        lo_sock *s = &g_lo[i];
        if (s->state != LO_OPEN) return LO_E(57, 107);   // ENOTCONN
        if (!buf && n) return LO_E(14, 14);   // EFAULT
        if (s->peer < 0 || s->shut) return done ? (long)done : LO_E(32, 32);   // EPIPE
        lo_sock *d = &g_lo[s->peer];
        if (d->shutrd) return (long)n;   // dropped
        unsigned long k = n - done < LO_BUF - d->len ? n - done : LO_BUF - d->len, to = (d->at + d->len) % LO_BUF, first = k < LO_BUF - to ? k : LO_BUF - to;
        if (k) { memcpy(d->buf + to, (const uint8_t *)buf + done, first); memcpy(d->buf, (const uint8_t *)buf + done + first, k - first); }
        d->len += (uint32_t)k; done += k; if (k) efd_changed();
        if (done == n) { NET_TRACE("socket::Send(%d, %lu bytes) -> to %d (loopback)", fd, n, LO_BASE + s->peer); return (long)done; }
        if (s->nonblock || (flags & SK_MSG_DONTWAIT)) return done ? (long)done : LO_E(SK_EAGAIN, LIBC_EAGAIN);
        efd_wait(-1);
    }
}
static long lo_done(long r, const int e[2]) { pthread_mutex_unlock(&g_efd_mu); return r < 0 ? socket_error(e[0], e[1]) : r; }   // unlocks; the cores' -1 becomes the call's error
long dm_lo_recv(int fd, void *buf, unsigned long n, int flags) { lo_own o = {0}; int e[2] = {0}; pthread_mutex_lock(&g_efd_mu); return lo_done(lo_recv_l(fd, &o, buf, n, flags, e), e); }
long dm_lo_send(int fd, const void *buf, unsigned long n, int flags) { lo_own o = {0}; int e[2] = {0}; pthread_mutex_lock(&g_efd_mu); return lo_done(lo_send_l(fd, &o, buf, n, flags, e), e); }
int dm_lo_shutdown(int fd, int how) {   // closing the writing side (1, 2) is the end of what the other end reads; closing the reading side (0, 2) drops what waits and what comes
    pthread_mutex_lock(&g_efd_mu); int i = lo_slot(fd);
    if (i < 0) return lo_fail(SK_EBADF, LIBC_EBADF);
    if (how < 0 || how > 2) return lo_fail(SK_EINVAL, LIBC_EINVAL);
    if (g_lo[i].state != LO_OPEN) return lo_fail(57, 107);   // ENOTCONN
    int changed = (how != 1 && !g_lo[i].shutrd) || (how >= 1 && !g_lo[i].shut);   // a side shut again is no change
    if (how != 1) { g_lo[i].shutrd = 1; g_lo[i].len = 0; }
    if (how >= 1) { g_lo[i].shut = 1; if (g_lo[i].peer >= 0) g_lo[g_lo[i].peer].eof = 1; }
    if (changed) efd_changed();
    pthread_mutex_unlock(&g_efd_mu); return 0;
}
// The vectors of a BSD msghdr (hle_online.c's sk_msghdr), for the C interface's SendMsg / RecvMsg. Sent one after another, so a socket that does not block stops at the first that does
// not fit whole; received in one read of what is there (so a peek sees each byte once), which waits as Recv does. No address, no control data
typedef struct { void *name; uint32_t namelen; struct { void *base; uint64_t len; } *iov; int32_t iovlen; void *control; uint32_t controllen; int32_t flags; } lo_msghdr;
long dm_lo_sendmsg(int fd, const void *msg, int flags) {   // one call on one socket: the mutex is held from the first look to the last vector, but in the waits, after which lo_mine tells
    const lo_msghdr *m = msg; long total = 0; char none = 0; lo_own o = {0}; int e[2] = {0};
    pthread_mutex_lock(&g_efd_mu);
    if (lo_send_l(fd, &o, &none, 0, flags, e) < 0) return lo_done(-1, e);   // the descriptor's and the connection's errors first, also with no vector to send
    if (!m || (m->iovlen && !m->iov)) { LO_E(14, 14); return lo_done(-1, e); }   // EFAULT
    if (m->iovlen < 0 || m->iovlen > 1024) { LO_E(40, 90); return lo_done(-1, e); }   // EMSGSIZE (BSD's UIO_MAXIOV)
    for (uint64_t i = 0, sum = 0; i < (uint64_t)m->iovlen; sum += m->iov[i++].len) if (m->iov[i].len > LO_LEN_MAX - sum) { LO_E(SK_EINVAL, LIBC_EINVAL); return lo_done(-1, e); }   // a sum the result cannot hold
    for (int i = 0; i < m->iovlen; i++) {
        if (!m->iov[i].len) continue;
        long r = lo_send_l(fd, &o, m->iov[i].base, m->iov[i].len, flags, e);
        if (r < 0) return lo_done(total ? total : -1, e);   // (closed, or the other end gone, after a part: that part's count)
        total += r;
        if ((uint64_t)r < m->iov[i].len) break;
    }
    return lo_done(total, e);
}
long dm_lo_recvmsg(int fd, void *msg, int flags) {
    lo_msghdr *m = msg; uint64_t cap = 0; char none; lo_own o = {0}; int e[2] = {0};
    pthread_mutex_lock(&g_efd_mu);
    if (lo_recv_l(fd, &o, &none, 0, flags, e) < 0) return lo_done(-1, e);
    if (!m || (m->iovlen && !m->iov)) { LO_E(14, 14); return lo_done(-1, e); }
    if (m->iovlen < 0 || m->iovlen > 1024) { LO_E(40, 90); return lo_done(-1, e); }
    int nv = m->iovlen;   // read once: the vectors are the game's memory, which another of its threads can write during the wait
    for (int i = 0; i < nv; i++) if (m->iov[i].len && !m->iov[i].base) { LO_E(14, 14); return lo_done(-1, e); }   // EFAULT, before anything is taken
    for (int i = 0; i < nv && cap < LO_BUF; i++) cap += m->iov[i].len < LO_BUF ? m->iov[i].len : LO_BUF;
    if (cap > LO_BUF) cap = LO_BUF;
    uint8_t *tmp = malloc(cap ? cap : 1); if (!tmp) { LO_E(55, 105); return lo_done(-1, e); }   // ENOBUFS
    long r = lo_recv_l(fd, &o, tmp, cap, flags, e);   // the socket the first look found, or EBADF
    for (long i = 0, at = 0; at < r && i < nv; i++) {   // never past the vectors, whatever their lengths say by now
        uint64_t k = m->iov[i].len < (uint64_t)(r - at) ? m->iov[i].len : (uint64_t)(r - at); void *to = m->iov[i].base;
        if (k && to) memcpy(to, tmp + at, k);
        at += (long)k;
    }
    free(tmp);
    if (r >= 0) { m->namelen = 0; m->controllen = 0; m->flags = 0; }
    return lo_done(r, e);
}
// SO_TYPE and SO_ACCEPTCONN; every other option reads 0 (SO_ERROR: no error pending). A value shorter than an int gets as much of it as fits, as on BSD. SetSockOpt keeps nothing
int dm_lo_getsockopt(int fd, int level, int opt, void *value, unsigned *len) {
    pthread_mutex_lock(&g_efd_mu); int i = lo_slot(fd);
    if (i < 0) return lo_fail(SK_EBADF, LIBC_EBADF);
    int32_t v = level != SK_SOL_SOCKET ? 0 : opt == SK_SO_TYPE ? SK_SOCK_STREAM : opt == SK_SO_ACCEPTCONN ? g_lo[i].state == LO_LISTEN : 0;
    pthread_mutex_unlock(&g_efd_mu);
    if (value && len) { if (*len > sizeof v) *len = sizeof v; memcpy(value, &v, *len); }
    return 0;
}
int dm_lo_setsockopt(int fd) { pthread_mutex_lock(&g_efd_mu); if (lo_slot(fd) < 0) return lo_fail(SK_EBADF, LIBC_EBADF); pthread_mutex_unlock(&g_efd_mu); return 0; }
int dm_lo_fcntl(int fd, int cmd, long arg, int *out) {   // 1 when fd is a loopback socket's number (*out: the result, EBADF for one that is not open)
    if (!dm_lo_fd(fd)) return 0;
    pthread_mutex_lock(&g_efd_mu); int i = lo_slot(fd);
    if (i < 0) *out = socket_error(SK_EBADF, LIBC_EBADF);
    else {
        if (cmd == SK_F_GETFL) *out = g_lo[i].nonblock;
        else if (cmd == SK_F_SETFL) { g_lo[i].nonblock = (int)(arg & LO_NONBLOCK); *out = 0; NET_TRACE("socket::Fcntl(%d, F_SETFL, %#lx) (loopback)", fd, arg); }
        else if (cmd == SK_F_GETFD || cmd == SK_F_SETFD) *out = 0;
        else *out = socket_error(SK_EINVAL, LIBC_EINVAL);
    }
    pthread_mutex_unlock(&g_efd_mu); return 1;
}
// Poll: eventfds and loopback sockets are waited on until one is ready or the timeout has passed, whatever wakes the wait meanwhile: counting a slice per wake-up ended a 300 ms poll
// after 100 ms, and a 90 ms one at the first write to an eventfd it did not have. The deadline is on the monotonic clock; each wait towards it, 100 ms at most, is on the condition
// variable's (EFD_CLOCK), so a wall clock set meanwhile can stretch or cut one wait where that is the wall clock, not the poll. An endless wait (any negative timeout) returns 0 once
// 100 ms have passed with no change to any eventfd or loopback socket, sk_idle's rule: it must return for the reasons given there.
// A poll waits on the descriptors it was called with, not on their numbers (own_snap): one closed meanwhile reports POLLNVAL, as on BSD, also when a new eventfd or socket has taken its
// number by then (the poll reported that one's events, or slept its whole timeout on a number nobody had); so does a number of the loopback sockets' range that is not open when the
// poll begins. Select has these as EBADF. A descriptor the host never made reports no event: before the loopback sockets above, Star Fox's HTTP
// thread polled two with a zero timeout, its wake-up socket that failed (-1) and a garbage one, and takes any failure but EINTR as fatal (main+0xbe2efc4). On a console a socket with
// nothing to say reports no event at the timeout, so that is the answer for every such descriptor: nothing ready, the timeout waited out, 0. Failing with ENETDOWN here made the loop abort
// DM_COOP: a poll that has one of the co-op module's virtual sockets in it (descriptors COOP_FD_BASE.. made by coop_vnet_socket) waits in short slices over both kinds: the module's queues for
// the virtual ones (coop_vnet_poll with no wait), the eventfd table for the others. A wait of -1 is the usual 100 ms idle, as sk_idle. The list is passed to the module 64 descriptors at
// a time, so one of any length gets every revents written
_Static_assert(LO_BASE == EFD_BASE + EFD_MAX, "own_snap takes the eventfds and the loopback sockets as one range");
typedef struct { uint8_t had[EFD_MAX + LO_MAX]; uint32_t seq[EFD_MAX + LO_MAX]; } own_snap;   // per descriptor from EFD_BASE: open when the poll began, and which one it was
static int own_seq(int fd, uint32_t *seq) { int k = efd_slot(fd); if (k >= 0) { *seq = g_efd[k].seq; return 1; } k = lo_slot(fd); if (k >= 0) *seq = g_lo[k].seq; return k >= 0; }
static int own_note(own_snap *s, int fd) { uint32_t seq; if (!own_seq(fd, &seq)) return 0; s->had[fd - EFD_BASE] = 1; s->seq[fd - EFD_BASE] = seq; return 1; }   // at the poll's start. Caller holds g_efd_mu
// own_ready for the descriptor the poll began with. quiet (Select's polls): no POLLHUP, which is no exceptional condition and comes with POLLIN and POLLOUT where those were asked
// for; it is the caller's word, never a bit of the events a game passes. Caller holds g_efd_mu
static int own_events(const own_snap *s, int fd, int ev, int quiet) {
    uint32_t seq; int i = fd - EFD_BASE;
    if (i < 0 || i >= EFD_MAX + LO_MAX) return 0;
    if (!s->had[i]) return dm_lo_fd(fd) ? SK_POLLNVAL : 0;
    if (!own_seq(fd, &seq) || seq != s->seq[i]) return SK_POLLNVAL;
    return own_ready(fd, ev) & (quiet ? ~SK_POLLHUP : ~0);
}
// Both mixed polls below keep their deadline on the monotonic clock: counting 2 ms a slice let a 100 ms poll last as long as its slices really took.
// kind: what each entry was at the call's first look (Poll's start, Select's check of its sets). One that was a co-op or services' socket and is none any more reports POLLNVAL
// (Select: EBADF) and is not taken for anything else; every other entry is the snapshot's. The host's own descriptors of a pass are looked at under one hold of the mutex, so
// what a pass reports is a state they had together
enum { SK_OWN, SK_COOP, SK_ONL, SK_POLL_LIMIT = 65536 };   // (the limit: more entries than any table of descriptors holds; BSD's EINVAL)
static int own_pass(sk_pollfd *p, uint64_t n, const own_snap *snap, int quiet, const uint8_t *kind) {   // revents of the SK_OWN entries; how many entries of the list have any
    int ready = 0;
    pthread_mutex_lock(&g_efd_mu);
    for (uint64_t i = 0; i < n; i++) { if (kind[i] == SK_OWN) p[i].revents = (int16_t)(p[i].fd >= 0 ? own_events(snap, p[i].fd, p[i].events, quiet) : 0); ready += p[i].revents != 0; }
    pthread_mutex_unlock(&g_efd_mu);
    return ready;
}
static int coop_mixed_poll(coop_node *cn, sk_pollfd *p, uint64_t n, int ms, const own_snap *snap, int quiet, const uint8_t *kind) {
    for (int64_t end = efd_now_ns() + (ms < 0 ? 100 : ms) * 1000000ll, left;;) {
        for (uint64_t base = 0; base < n;) {
            coop_pollfd v[64];
            uint64_t count = n - base < 64 ? n - base : 64;
            for (uint64_t i = 0; i < count; i++) {
                uint64_t at = base + i;
                int virt = kind[at] == SK_COOP && coop_vnet_is(cn, p[at].fd);
                v[i].fd = virt ? p[at].fd : -1;
                v[i].events = p[at].events;
                v[i].revents = 0;
            }
            int poll_result = coop_vnet_poll(cn, v, count, 0);
            if (poll_result < 0) return dm_coop_ret(poll_result);
            for (uint64_t i = 0; i < count; i++) {
                uint64_t at = base + i;
                if (kind[at] != SK_OWN) p[at].revents = (int16_t)(v[i].fd >= 0 ? v[i].revents : kind[at] == SK_COOP ? SK_POLLNVAL : 0);   // (a services' socket here: no event, as before)
            }
            base += count;
        }
        int ready = own_pass(p, n, snap, quiet, kind);
        if (ready || (left = end - efd_now_ns()) <= 0) return ready;
        dm_guest_sleep_ns(left < 2000000 ? left : 2000000);
    }
}
// A poll with one of the in-host services' sockets in it (hle_online.h): in 2 ms slices over those and the eventfds (gRPC polls its sockets with its wake-up eventfd), as
// coop_mixed_poll does for the co-op module's
static int onl_mixed_poll(sk_pollfd *p, uint64_t n, int ms, const own_snap *snap, int quiet, const uint8_t *kind) {
    for (int64_t end = efd_now_ns() + (ms < 0 ? 100 : ms) * 1000000ll, left;;) {
        for (uint64_t i = 0; i < n; i++) if (kind[i] != SK_OWN) p[i].revents = (int16_t)(kind[i] != SK_ONL ? 0 : dm_onl_fd(p[i].fd) ? dm_onl_revents(p[i].fd, p[i].events) : SK_POLLNVAL);   // (a co-op socket here: no event, as before)
        int ready = own_pass(p, n, snap, quiet, kind);
        if (ready || (left = end - efd_now_ns()) <= 0) { if (n) NET_TRACE("socket::Poll(%llu descriptors, first %d events %#x, %d ms) -> %d ready, first revents %#x", (unsigned long long)n, p[0].fd, p[0].events, ms, ready, p[0].revents); return ready; }
        dm_guest_sleep_ns(left < 2000000 ? left : 2000000);
    }
}
// The poll of a list whose eventfds and loopback sockets are in snap and whose co-op and services' sockets are marked in kind (NULL: none), both taken by the caller when it first
// looked at the list: Poll at its start, Select while it checks its sets, so no descriptor is looked up by its number a second time to learn what it is. Each pass looks at the
// descriptors before it asks whether the time is up, so a close seen when the thread runs again is reported and not lost to the timeout. An endless wait ends when 100 ms have passed
// without a change (g_efd_changes): a wake-up with none does not start that time again
static int sk_poll_snap(sk_pollfd *p, uint64_t n, int ms, const own_snap *snap, int quiet, const uint8_t *kind) {
    if (kind) {
        for (uint64_t i = 0; i < n; i++) if (kind[i] == SK_ONL) return onl_mixed_poll(p, n, ms, snap, quiet, kind);
        return coop_mixed_poll(dm_coop_node(), p, n, ms, snap, quiet, kind);
    }
    int any = 0, ready;
    for (uint64_t i = 0; i < n; i++) if (p[i].fd >= 0) {
        if (dm_lo_fd(p[i].fd) || (p[i].fd >= EFD_BASE && p[i].fd < EFD_BASE + EFD_MAX && snap->had[p[i].fd - EFD_BASE])) { any = 1; continue; }
        static _Atomic int once; if (!atomic_exchange(&once, 1)) LOG("socket: Poll of %llu descriptors with one the host never made (fd %d, events %#x; %d ms): nothing ready at the timeout", (unsigned long long)n, p[i].fd, p[i].events, ms);
    }
    if (!any) { for (uint64_t i = 0; i < n; i++) p[i].revents = 0; return sk_idle(ms); }
    pthread_mutex_lock(&g_efd_mu);
    uint64_t seen = g_efd_changes;
    for (int64_t now = efd_now_ns(), end = now + ms * 1000000ll, idle = now + 100000000;; now = efd_now_ns()) {
        ready = 0;
        for (uint64_t i = 0; i < n; i++) { p[i].revents = (int16_t)(p[i].fd >= 0 ? own_events(snap, p[i].fd, p[i].events, quiet) : 0); ready += p[i].revents != 0; }
        if (ready || !ms) break;   // ready, or a zero timeout
        if (ms < 0) {   // an endless wait: until 100 ms pass with no change
            if (seen != g_efd_changes) { seen = g_efd_changes; idle = now + 100000000; }
            if (now >= idle) break;
            efd_wait(idle - now);
        } else {
            if (now >= end) break;   // the time is up
            efd_wait(end - now);
        }
    }
    pthread_mutex_unlock(&g_efd_mu);
    return ready;
}
static int sk_kind(coop_node *cn, int onl, int fd) { return fd < 0 ? SK_OWN : onl && dm_onl_fd(fd) ? SK_ONL : cn && fd >= COOP_FD_BASE && coop_vnet_is(cn, fd) ? SK_COOP : SK_OWN; }
int dm_sk_poll(void *fds, uint64_t n, int ms) {   // also hle_offline.c's plain pollfd form
    if (n > SK_POLL_LIMIT) return socket_error(SK_EINVAL, LIBC_EINVAL);
    if (!fds && n) return socket_error(14, 14);   // EFAULT
    sk_pollfd *p = fds; own_snap snap = {{0}, {0}}; uint8_t on_stack[256], *kind = NULL; int onl = dm_onl_on(), virt = 0;
    coop_node *cn = dm_coop_node();   // made (once) before the eventfd lock is taken
    pthread_mutex_lock(&g_efd_mu); for (uint64_t i = 0; i < n; i++) if (p[i].fd >= 0) own_note(&snap, p[i].fd); pthread_mutex_unlock(&g_efd_mu);
    for (uint64_t i = 0; i < n && !virt; i++) virt = sk_kind(cn, onl, p[i].fd) != SK_OWN;
    if (virt) {
        kind = n <= sizeof on_stack ? on_stack : malloc(n);
        if (!kind) return socket_error(12, 12);   // ENOMEM
        for (uint64_t i = 0; i < n; i++) kind[i] = (uint8_t)sk_kind(cn, onl, p[i].fd);
    }
    int r = sk_poll_snap(p, n, ms, &snap, 0, kind);
    if (kind != on_stack) free(kind);
    return r;
}
int dm_sk_select(int nfds, const uint64_t *r, const uint64_t *w, const uint64_t *e, const int64_t *tv) {   // fd_set: 1024 bits; timeval: {i64 seconds, i64 microseconds}
    uint64_t *sets[3] = {(uint64_t *)r, (uint64_t *)w, (uint64_t *)e}, want[3][16] = {{0}}; int any = 0; int64_t ms = -1;
    if (tv) {   // in milliseconds, rounded up (rounded down, a wait shorter than one was none: the caller's loop spun) and held to what Poll's int takes (the cast of a longer one wrapped)
        if (tv[0] < 0 || tv[1] < 0) return socket_error(SK_EINVAL, LIBC_EINVAL);
        ms = tv[0] > INT32_MAX / 1000 || tv[1] > INT32_MAX ? INT32_MAX : tv[0] * 1000 + (tv[1] + 999) / 1000;
        if (ms > INT32_MAX) ms = INT32_MAX;
    }
    if (nfds > 1024) nfds = 1024;
    coop_node *cn = dm_coop_node();   // made (once) before the eventfd lock is taken
    int onl = dm_onl_on(), virt = 0; uint8_t fk[1024];   // what each number is at this check (SK_OWN, SK_COOP, SK_ONL)
    own_snap snap = {{0}, {0}};   // which eventfd or loopback socket each number is at this check: the poll below waits on those, and one closed from here on is EBADF, reused or not
    pthread_mutex_lock(&g_efd_mu);
    for (int k = 0; k < 3; k++) for (int fd = 0; sets[k] && fd < nfds; fd++) if (sets[k][fd >> 6] >> (fd & 63) & 1) {
        fk[fd] = own_note(&snap, fd) || dm_lo_fd(fd) ? SK_OWN : cn && fd >= COOP_FD_BASE && coop_vnet_is(cn, fd) ? SK_COOP : dm_onl_fd(fd) ? SK_ONL : 0xff;   // (a loopback number not open: Poll's POLLNVAL, EBADF below)
        if (fk[fd] == 0xff) { pthread_mutex_unlock(&g_efd_mu); return sk_fail(); }
        virt |= fk[fd] != SK_OWN && (fk[fd] == SK_COOP || onl);
        want[k][fd >> 6] |= 1ull << (fd & 63); any = 1;
    }
    pthread_mutex_unlock(&g_efd_mu);
    if (!any) return sk_idle(ms);
    sk_pollfd p[(EFD_MAX + LO_MAX + DM_COOP_FD_MAX + 64) * 3]; unsigned char from[sizeof p / sizeof *p]; uint8_t kind[sizeof p / sizeof *p];
    int np = 0, ev[3] = {SK_POLLIN, SK_POLLOUT, 0};
    for (int k = 0; k < 3; k++) for (int fd = 0; fd < nfds; fd++) if (want[k][fd >> 6] >> (fd & 63) & 1 && np < (EFD_MAX + LO_MAX + DM_COOP_FD_MAX + 64) * 3) {
        from[np] = (unsigned char)k; kind[np] = fk[fd] == SK_ONL && !onl ? SK_OWN : fk[fd]; p[np++] = (sk_pollfd){fd, (int16_t)ev[k], 0};
    }
    int got = sk_poll_snap(p, (uint64_t)np, (int)ms, &snap, 1, virt ? kind : NULL);   // quiet: a hang-up alone sets no bit, so it must not end the wait either
    if (got < 0) return got;
    // A co-op or services' socket can close after the check above, as an eventfd or a loopback socket can: each is POLLNVAL from the poll. Select reports EBADF, not
    // Poll's POLLNVAL; leave all caller sets untouched on this error.
    for (int i = 0; i < np; i++) if (p[i].revents & SK_POLLNVAL) return socket_error(SK_EBADF, LIBC_EBADF);
    for (int k = 0; k < 3; k++) if (sets[k]) for (int fd = 0; fd < nfds; fd++) if (want[k][fd >> 6] >> (fd & 63) & 1) sets[k][fd >> 6] &= ~(1ull << (fd & 63));
    for (int i = 0; i < np; i++) if (p[i].revents) { int k = from[i]; sets[k][p[i].fd >> 6] |= 1ull << (p[i].fd & 63); }
    return got;
}
SKF("_ZN2nn6socket6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE", h_sk_Socket, int a, int b, int c) { if (dm_onl_on()) return dm_onl_socket(a, b, c); coop_node *cn = dm_coop_node(); if (cn) return dm_coop_ret(coop_vnet_socket(cn, a, b, c)); int s = dm_lo_socket(a, b, c); return s == -2 ? sk_fail() : s; }
SKF("_ZN2nn6socket4BindEiPKNS0_8SockAddrEj", h_sk_Bind, int s, const void *a, unsigned n) { if (dm_lo_fd(s)) return dm_lo_bind(s, a, n); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_bind(dm_coop_node(), s, a, n)); return sk_fail(); }
SKF("_ZN2nn6socket7ConnectEiPKNS0_8SockAddrEj", h_sk_Connect, int s, const void *a, unsigned n) { if (dm_lo_fd(s)) return dm_lo_connect(s, a, n); if (dm_onl_fd(s)) return dm_onl_connect(s, a, n); return sk_fail(); }
SKF("_ZN2nn6socket6ListenEii", h_sk_Listen, int s, int n) { (void)n; return dm_lo_fd(s) ? dm_lo_listen(s) : sk_fail(); }   // the backlog is not kept: 64 sockets is all there is
SKF("_ZN2nn6socket6AcceptEiPNS0_8SockAddrEPj", h_sk_Accept, int s, void *a, unsigned *n) { return dm_lo_fd(s) ? dm_lo_accept(s, a, n) : sk_fail(); }
SKF("_ZN2nn6socket5CloseEi", h_sk_Close, int s) { if (dm_onl_fd(s)) return dm_onl_close(s); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_close(dm_coop_node(), s)); if (efd_close(s)) return 0; if (dm_lo_fd(s)) return lo_close(s) ? 0 : socket_error(SK_EBADF, LIBC_EBADF); return sk_fail(); }
SKF("_ZN2nn6socket11GetPeerNameEiPNS0_8SockAddrEPj", h_sk_GetPeerName, int s, void *a, unsigned *n) { if (dm_lo_fd(s)) return dm_lo_name(s, 1, a, n); if (dm_onl_fd(s)) return dm_onl_name(s, 1, a, n); return sk_fail(); }
SKF("_ZN2nn6socket11GetSockNameEiPNS0_8SockAddrEPj", h_sk_GetSockName, int s, void *a, unsigned *n) { if (dm_lo_fd(s)) return dm_lo_name(s, 0, a, n); if (dm_onl_fd(s)) return dm_onl_name(s, 0, a, n); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_getsockname(dm_coop_node(), s, a, n)); return sk_fail(); }
SKF("_ZN2nn6socket10GetSockOptEiNS0_5LevelENS0_6OptionEPvPj", h_sk_GetSockOpt, int s, int l, int o, void *v, unsigned *n) { if (dm_lo_fd(s)) return dm_lo_getsockopt(s, l, o, v, n); if (dm_onl_fd(s)) return dm_onl_getsockopt(s, l, o, v, n); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_getsockopt(dm_coop_node(), s, l, o, v, n)); return sk_fail(); }
SKF("_ZN2nn6socket10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj", h_sk_SetSockOpt, int s, int l, int o, const void *v, unsigned n) { if (dm_lo_fd(s)) return dm_lo_setsockopt(s); if (dm_onl_fd(s)) return dm_onl_setsockopt(s, l, o, v, n); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_setsockopt(dm_coop_node(), s, l, o, v, n)); return sk_fail(); }
SKF("_ZN2nn6socket5FcntlEiNS0_12FcntlCommandEz", h_sk_Fcntl, int s, int c, long a) { if (dm_onl_fd(s)) return dm_onl_fcntl(s, c, a); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_fcntl(dm_coop_node(), s, c, (int)a)); int r; return efd_fcntl(s, c, a, &r) || dm_lo_fcntl(s, c, a, &r) ? r : sk_fail(); }
// SDK 21 overloads Star Fox imports: plain sockaddr, the ShutdownMethod enum, Read / Write and a name lookup without options; SetAllocator keeps nothing, as no session is created
SKF("_ZN2nn6socket11GetPeerNameEiP8sockaddrPj", h_sk_GetPeerName21, int s, void *a, unsigned *n) { if (dm_lo_fd(s)) return dm_lo_name(s, 1, a, n); if (dm_onl_fd(s)) return dm_onl_name(s, 1, a, n); return sk_fail(); }
SKF("_ZN2nn6socket8ShutdownEiNS0_14ShutdownMethodE", h_sk_Shutdown21, int s, int how) { if (dm_lo_fd(s)) return dm_lo_shutdown(s, how); if (dm_onl_fd(s)) return dm_onl_shutdown(s, how); if (dm_coop_vfd(s)) return 0; return sk_fail(); }
HLE_FORCE("_ZN2nn6socket4ReadEiPvm", SK_CUT, long, h_sk_Read, int s, void *b, unsigned long n) { if (dm_lo_fd(s)) return dm_lo_recv(s, b, n, 0); if (dm_onl_fd(s)) return dm_onl_recv(s, b, n, 0); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_recvfrom(dm_coop_node(), s, b, n, 0, NULL, NULL)); return sk_fail(); }
HLE_FORCE("_ZN2nn6socket5WriteEiPKvm", SK_CUT, long, h_sk_Write, int s, const void *b, unsigned long n) { if (dm_lo_fd(s)) return dm_lo_send(s, b, n, 0); if (dm_onl_fd(s)) return dm_onl_send(s, b, n, 0); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_sendto(dm_coop_node(), s, b, n, 0, NULL, 0)); return sk_fail(); }
HLE_FORCE("_ZN2nn6socket16GetHostEntByNameEPKc", "name resolution (cut): NULL", void *, h_sk_GetHostEnt21, const char *n) { (void)n; sk_fail(); return NULL; }
HLE_FORCE("_ZN2nn6socket12SetAllocatorEPNS_14MemoryResourceE", "socket library allocator; no session is created, ignored", void, h_sk_SetAlloc, void *r) { (void)r; }
SKF("_ZN2nn6socket4PollEPNS0_6PollFdEmi", h_sk_Poll, void *f, unsigned long n, int t) { return dm_sk_poll(f, n, t); }
// The C library's poll (SDK 21's nnmusl, Star Fox): it needs the socket state of the initialization cut above and fails with EFAULT without it, which the game's loop takes as fatal, so it goes
// to the host's Poll too. That C library numbers a socket as the socket library's descriptor with a mark over it (0x0303 << 16, put on by its socket() and accept()); every call of its own
// takes the mark off again, and so does its poll, which is why it is taken off here
enum { LIBC_SOCK_MARK = 0x03030000, LIBC_POLL_MAX = 256 };
HLE_FORCE("poll", "the C library's poll, served by the host's Poll with the C library's socket marks taken off", int, h_libc_Poll, void *f, unsigned long n, int t) {
    if (n > SK_POLL_LIMIT) return socket_error(SK_EINVAL, LIBC_EINVAL);   // Poll's own limit, asked here too: the copy below could not be sized
    if (!f) return dm_sk_poll(f, n, t);   // EFAULT, or with no descriptor just the wait
    sk_pollfd *p = f, on_stack[LIBC_POLL_MAX], *q = n <= LIBC_POLL_MAX ? on_stack : malloc(n * sizeof *q);
    if (!q) return socket_error(12, 12);   // ENOMEM
    for (unsigned long i = 0; i < n; i++) { q[i] = p[i]; if (q[i].fd >= 0 && (q[i].fd & 0x7fff0000) == LIBC_SOCK_MARK) q[i].fd &= 0xffff; }
    int r = dm_sk_poll(q, n, t);
    for (unsigned long i = 0; i < n; i++) p[i].revents = q[i].revents;
    if (q != on_stack) free(q);
    return r;
}
SKF("_ZN2nn6socket6SelectEiPNS0_5FdSetES2_S2_PNS0_7TimeValE", h_sk_Select, int n, void *r, void *w, void *e, void *t) { return dm_sk_select(n, r, w, e, t); }
SKF("_ZN2nn6socket17ResolverGetOptionEPNS0_14ResolverOptionENS0_17ResolverOptionKeyE", h_sk_ResGet, void *o, int k) { (void)o; (void)k; return sk_fail(); }
SKF("_ZN2nn6socket17ResolverSetOptionERKNS0_14ResolverOptionE", h_sk_ResSet, const void *o) { (void)o; return sk_fail(); }
HLE_FORCE("_ZN2nn6socket4RecvEiPvmNS0_7MsgFlagE", SK_CUT, long, h_sk_Recv, int s, void *b, unsigned long n, int f) { if (dm_lo_fd(s)) return dm_lo_recv(s, b, n, f); if (dm_onl_fd(s)) return dm_onl_recv(s, b, n, f); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_recvfrom(dm_coop_node(), s, b, n, f, NULL, NULL)); return sk_fail(); }
HLE_FORCE("_ZN2nn6socket8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj", SK_CUT, long, h_sk_RecvFrom, int s, void *b, unsigned long n, int f, void *a, unsigned *al) { if (dm_lo_fd(s)) return dm_lo_recv(s, b, n, f); if (dm_onl_fd(s)) return dm_onl_recv(s, b, n, f); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_recvfrom(dm_coop_node(), s, b, n, f, a, al)); return sk_fail(); }
HLE_FORCE("_ZN2nn6socket4SendEiPKvmNS0_7MsgFlagE", SK_CUT, long, h_sk_Send, int s, const void *b, unsigned long n, int f) { if (dm_lo_fd(s)) return dm_lo_send(s, b, n, f); if (dm_onl_fd(s)) return dm_onl_send(s, b, n, f); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_sendto(dm_coop_node(), s, b, n, f, NULL, 0)); return sk_fail(); }
HLE_FORCE("_ZN2nn6socket11GetAddrInfoEPKcS2_PKNS0_8AddrInfoEPPS3_", "name resolution (cut): EAI_FAIL", int, h_sk_GetAddrInfo, const char *h, const char *s, const void *hint, void **res) {
    (void)hint; int r = dm_onl_getaddrinfo(h, s, res); if (r >= 0) return r;
    if (res) *res = NULL; return 4;   // EAI_FAIL
}
HLE_FORCE("_ZN2nn6socket12FreeAddrInfoEPNS0_8AddrInfoE", "pairs with GetAddrInfo (cut)", void, h_sk_FreeAddrInfo, void *ai) { dm_onl_freeaddrinfo(ai); }
HLE_FORCE("_ZN2nn6socket16GetHostEntByNameEPKcPKNS0_14ResolverOptionEm", "name resolution (cut): NULL", void *, h_sk_GetHostEnt, const char *n, const void *o, unsigned long c) { (void)n; (void)o; (void)c; sk_fail(); return NULL; }
// Host descriptors occupy ranges above nnmusl's table. Unity uses POSIX operations
// on them, but ordinary files and stdio must still go through the SDK.
// An eventfd's number that is not open is the SDK's to answer, as before. Whether it is open is asked by the operation itself, in its one look at the descriptor (efd_read's -3,
// efd_close, efd_fcntl), and the socket library's Close and Fcntl take the mutex once for a loopback socket too: asked beforehand, an eventfd closed and its number taken in between had the operation done on the new one as if on a descriptor the caller held
static int sk_owns_open(int fd) {
    if (efd_range(fd)) {
        pthread_mutex_lock(&g_efd_mu);
        int open = efd_slot(fd) >= 0;
        pthread_mutex_unlock(&g_efd_mu);
        return open;
    }
    if (dm_lo_fd(fd)) return 1;   // the whole range: one not open is the host's to refuse (EBADF), not a number of the C library's
    return fd >= 64 && (dm_onl_fd(fd) || dm_coop_vfd(fd));   // 0..63 belong to nnmusl
}
enum { LIBC_NONBLOCK = 0x800 };   // libc uses Linux flags. The socket service uses BSD flags for eventfd.
HLE_FORCE("close", "close host descriptors or forward to the SDK", int, h_libc_Close, int fd) {
    if (efd_range(fd)) { if (efd_close(fd)) return 0; }
    else if (sk_owns_open(fd)) return h_sk_Close(fd);
    int (*fn)(int) = guest_sym("close");
    return fn ? fn(fd) : socket_error(SK_EBADF, LIBC_EBADF);
}
HLE_FORCE("fcntl", "control host descriptors or forward to the SDK", int, h_libc_Fcntl, int fd, int cmd, intptr_t arg) {
    long to = cmd == SK_F_SETFL && (arg & LIBC_NONBLOCK) ? (arg & ~LIBC_NONBLOCK) | SK_O_NONBLOCK : arg; int result, ours = 1;
    if (efd_range(fd)) ours = efd_fcntl(fd, cmd, to, &result);
    else if (sk_owns_open(fd)) result = h_sk_Fcntl(fd, cmd, to);
    else ours = 0;
    if (ours) return cmd == SK_F_GETFL && result >= 0 && (result & SK_O_NONBLOCK) ? (result & ~SK_O_NONBLOCK) | LIBC_NONBLOCK : result;
    int (*fn)(int, int, intptr_t) = guest_sym("fcntl");
    return fn ? fn(fd, cmd, arg) : socket_error(SK_EBADF, LIBC_EBADF);
}
HLE_FORCE("read", "read host descriptors or forward to the SDK", long, h_libc_Read, int fd, void *buf, unsigned long n) {
    if (efd_range(fd)) {
        uint64_t value; int r = n < sizeof value || !buf ? (sk_owns_open(fd) ? (n < sizeof value ? -4 : -5) : -3) : efd_read(fd, &value);
        if (r == -5) return socket_error(14, 14);   // EFAULT
        if (r != -3) { if (r) return efd_result(r); memcpy(buf, &value, sizeof value); return sizeof value; }
    } else if (sk_owns_open(fd)) return h_sk_Read(fd, buf, n);
    long (*fn)(int, void *, unsigned long) = guest_sym("read");
    return fn ? fn(fd, buf, n) : socket_error(SK_EBADF, LIBC_EBADF);
}
HLE_FORCE("write", "write host descriptors or forward to the SDK", long, h_libc_Write, int fd, const void *buf, unsigned long n) {
    if (efd_range(fd)) {
        uint64_t value = 0; int r;
        if (n < sizeof value || !buf) r = sk_owns_open(fd) ? (n < sizeof value ? -4 : -5) : -3;
        else { memcpy(&value, buf, sizeof value); r = efd_write(fd, value); }
        if (r == -5) return socket_error(14, 14);   // EFAULT
        if (r != -3) return r ? efd_result(r) : 8;
    } else if (sk_owns_open(fd)) return h_sk_Write(fd, buf, n);
    long (*fn)(int, const void *, unsigned long) = guest_sym("write");
    return fn ? fn(fd, buf, n) : socket_error(SK_EBADF, LIBC_EBADF);
}
HLE_FORCE("_ZN2nn6socket12GetLastErrorEv", "socket error code kept by the host", int, h_sk_GetLastError, void) { return t_skerr; }
// C interface
SKF("nnsocketSocket", h_nsk_Socket, int a, int b, int c) { return h_sk_Socket(a, b, c); }
SKF("nnsocketBind", h_nsk_Bind, int s, const void *a, unsigned n) { return h_sk_Bind(s, a, n); }
SKF("nnsocketConnect", h_nsk_Connect, int s, const void *a, unsigned n) { return h_sk_Connect(s, a, n); }
SKF("nnsocketClose", h_nsk_Close, int s) { return h_sk_Close(s); }
SKF("nnsocketGetPeerName", h_nsk_GetPeerName, int s, void *a, unsigned *n) { return h_sk_GetPeerName(s, a, n); }
SKF("nnsocketGetSockName", h_nsk_GetSockName, int s, void *a, unsigned *n) { return h_sk_GetSockName(s, a, n); }
SKF("nnsocketGetSockOpt", h_nsk_GetSockOpt, int s, int l, int o, void *v, unsigned *n) { return h_sk_GetSockOpt(s, l, o, v, n); }
SKF("nnsocketSetSockOpt", h_nsk_SetSockOpt, int s, int l, int o, const void *v, unsigned n) { return h_sk_SetSockOpt(s, l, o, v, n); }
SKF("nnsocketFcntl", h_nsk_Fcntl, int s, int c, long a) { return h_sk_Fcntl(s, c, a); }
SKF("nnsocketPoll", h_nsk_Poll, void *f, unsigned long n, int t) { return dm_sk_poll(f, n, t); }
SKF("nnsocketResolverGetOption", h_nsk_ResGet, void *o, int k) { (void)o; (void)k; return sk_fail(); }
SKF("nnsocketResolverSetOption", h_nsk_ResSet, const void *o) { (void)o; return sk_fail(); }
HLE_FORCE("nnsocketRecv", SK_CUT, long, h_nsk_Recv, int s, void *b, unsigned long n, int f) { if (dm_lo_fd(s)) return dm_lo_recv(s, b, n, f); if (dm_onl_fd(s)) return dm_onl_recv(s, b, n, f); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_recvfrom(dm_coop_node(), s, b, n, f, NULL, NULL)); return sk_fail(); }
HLE_FORCE("nnsocketSend", SK_CUT, long, h_nsk_Send, int s, const void *b, unsigned long n, int f) { if (dm_lo_fd(s)) return dm_lo_send(s, b, n, f); if (dm_onl_fd(s)) return dm_onl_send(s, b, n, f); if (dm_coop_vfd(s)) return dm_coop_ret(coop_vnet_sendto(dm_coop_node(), s, b, n, f, NULL, 0)); return sk_fail(); }
HLE_FORCE("nnsocketGetHostByNameWithOptions", "name resolution (cut): NULL", void *, h_nsk_GetHost, const char *n, const void *o, unsigned long c) { (void)n; (void)o; (void)c; sk_fail(); return NULL; }
HLE_FORCE("nnsocketGetLastErrno", "socket error code kept by the host", int, h_nsk_GetErrno, void) { return t_skerr; }
HLE_FORCE("nnsocketSetLastErrno", "socket error code kept by the host", void, h_nsk_SetErrno, int e) { t_skerr = e; }

// ---------- ssl: offline, Initialize and a context's Create / Destroy succeed, everything else that contacts the service fails ----------
// A context is a session of the local ssl service, so on Horizon Create works with no network and only a connection needs one; DRAGON QUEST BUILDERS 2 ends its startup when Create fails (main+0x861260).
// Not cut: Context / Connection construction and destruction, Context::GetContextId (only read and write game objects).
#define SSF(m, cname, ...) HLE_FORCE(m, "ssl service (cut): fails", Result, cname, __VA_ARGS__)
// The system's built-in CA certificates, which a game with a TLS library of its own asks for to check its servers against. With the in-host services running
// (hle_online.h) each certificate asked for is their CA, so the game's library accepts their certificates and no other server's; else there is none (0, the call fails).
// The buffer gets one record a certificate {u32 id, u32 status (1: enabled and trusted), u64 size, u8 *DER}, then the DER data the records point at; the records are the
// array the caller reads (*out). → the bytes needed, also when out / buf are NULL (the size query)
uint32_t dm_ssl_builtin(void **out, uint8_t *buf, unsigned cap, const uint32_t *ids, unsigned n) {
    size_t len; const uint8_t *der = dm_onl_ca(&len);
    if (!der || !n) return 0;
    typedef struct { uint32_t id, status; uint64_t size; uint8_t *data; } info_t;
    size_t need = n * (sizeof(info_t) + len);
    if (!buf) return (uint32_t)need;
    if (cap < need) return 0;
    info_t *info = (info_t *)buf; uint8_t *data = buf + n * sizeof *info;
    for (unsigned i = 0; i < n; i++) { memcpy(data + i * len, der, len); info[i] = (info_t){ids ? ids[i] : 1, 1, len, data + i * len}; }
    if (out) *out = info;
    NET_TRACE("ssl::GetBuiltInCertificates: %u certificate(s) asked for, each answered with the in-host services' CA (%zu bytes)", n, len);
    return (uint32_t)need;
}
HLE_FORCE("_ZN2nn3ssl10InitializeEv", "same as nnsslInitialize: succeeds, creates no session (cut)", Result, h_ssl_InitCpp, void) { return RES_OK; }
HLE_FORCE("_ZN2nn3ssl8FinalizeEv", "pairs with Initialize (cut)", Result, h_ssl_FinCpp, void) { return RES_OK; }
HLE_FORCE("_ZN2nn3ssl7Context6CreateENS1_10SslVersionE", "a session of the local ssl service: succeeds offline, connects to nothing (cut)", Result, h_ssl_CtxCreate, void *self, int v) { (void)self; (void)v; return RES_OK; }
HLE_FORCE("_ZN2nn3ssl7Context7DestroyEv", "pairs with Create (cut)", Result, h_ssl_CtxDestroy, void *self) { (void)self; return RES_OK; }
SSF("_ZN2nn3ssl7Context19RegisterInternalPkiEPmNS1_11InternalPkiE", h_ssl_CtxRegPki, void *self, uint64_t *id, int p) { (void)self; (void)id; (void)p; return RES_FAIL; }
SSF("_ZN2nn3ssl7Context9RemovePkiEm", h_ssl_CtxRemovePki, void *self, uint64_t id) { (void)self; (void)id; return RES_FAIL; }
SSF("_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", h_ssl_BiBufSize, uint32_t *o, void *ids, unsigned n) { (void)ids; uint32_t need = dm_ssl_builtin(NULL, NULL, 0, ids, n); if (o) *o = need; return need ? RES_OK : RES_FAIL; }
SSF("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS1_22BuiltInCertificateInfoEPhjPNS0_15CaCertificateIdEj", h_ssl_BiCerts, void **o, uint8_t *b, unsigned bs, void *ids, unsigned n) { return dm_ssl_builtin(o, b, bs, ids, n) ? RES_OK : RES_FAIL; }
SSF("_ZN2nn3ssl10Connection6CreateEPNS0_7ContextE", h_ssl_CnCreate, void *self, void *ctx) { (void)self; (void)ctx; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection7DestroyEv", h_ssl_CnDestroy, void *self) { (void)self; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection11DoHandshakeEv", h_ssl_CnHandshake, void *self) { (void)self; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection11SetHostNameEPKcj", h_ssl_CnHost, void *self, const char *h, unsigned n) { (void)self; (void)h; (void)n; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection9SetIoModeENS1_6IoModeE", h_ssl_CnIoMode, void *self, int m) { (void)self; (void)m; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection19SetSessionCacheModeENS1_16SessionCacheModeE", h_ssl_CnCache, void *self, int m) { (void)self; (void)m; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection19SetSocketDescriptorEi", h_ssl_CnSock, void *self, int s) { (void)self; (void)s; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection12GetLastErrorEPNS_6ResultE", h_ssl_CnLastErr, void *self, uint32_t *r) { (void)self; if (r) *r = RES_FAIL; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection18GetVerifyCertErrorEPNS_6ResultE", h_ssl_CnVerifyErr, void *self, uint32_t *r) { (void)self; if (r) *r = RES_FAIL; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection4PeekEPcPij", h_ssl_CnPeek, void *self, char *b, int *o, unsigned n) { (void)self; (void)b; (void)n; if (o) *o = 0; return RES_FAIL; }
SSF("_ZN2nn3ssl10Connection4PollEPNS1_9PollEventES3_j", h_ssl_CnPoll, void *self, void *o, void *i, unsigned t) { (void)self; (void)o; (void)i; (void)t; return RES_FAIL; }
HLE_FORCE("_ZN2nn3ssl10Connection4ReadEPcj", "ssl service (cut): read returns -1", int, h_ssl_CnRead, void *self, char *b, unsigned n) { (void)self; (void)b; (void)n; return -1; }
HLE_FORCE("_ZN2nn3ssl10Connection5WriteEPKcj", "ssl service (cut): write returns -1", int, h_ssl_CnWrite, void *self, const char *b, unsigned n) { (void)self; (void)b; (void)n; return -1; }
// C interface: all return nnResult
// Offline every one fails, as before. With the in-host services running (hle_online.h) a connection on one of their sockets is served: the ssl service is the system's,
// so the TLS of such a connection is the host's to end, and it ends it by taking none: after the handshake call the socket carries the application's bytes
// (dm_onl_plain), Read and Write are the socket's. A client with its own TLS library (gRPC) never comes here. The argument lists are those of the callers in
// The Duskbloods Network Test (its HTTP library's back end, main+0x971160..0x971f20); the result "would block" is module 123, description 204.
#define SSC(m, cname) HLE_FORCE(m, "ssl service (cut): fails", Result, cname, void) { return RES_FAIL; }
enum { NSSL_MAX = 32, NSSL_NONBLOCKING = 2, NSSL_MSG_PEEK = 2, NSSL_MSG_DONTWAIT = 0x80 };
#define NSSL_WOULD_BLOCK 0x1987Bu
static struct { const void *obj; int fd, nonblock, shook; char host[128]; } g_nssl[NSSL_MAX];
static pthread_mutex_t g_nssl_mu = PTHREAD_MUTEX_INITIALIZER;
static int nssl_slot(const void *obj) { for (int i = 0; i < NSSL_MAX; i++) if (g_nssl[i].obj == obj) return i; return -1; }   // caller holds g_nssl_mu
static int nssl_fd(const void *obj, int *nonblock) {   // the connection's socket once the handshake is done, else -1
    pthread_mutex_lock(&g_nssl_mu); int i = obj ? nssl_slot(obj) : -1, fd = i >= 0 && g_nssl[i].shook ? g_nssl[i].fd : -1; if (i >= 0 && nonblock) *nonblock = g_nssl[i].nonblock; pthread_mutex_unlock(&g_nssl_mu);
    return fd;
}
static Result nssl_io(long r, int *out) {   // a socket call's result as the service's
    if (r >= 0) { if (out) *out = (int)r; return RES_OK; }
    return t_skerr == SK_EAGAIN ? NSSL_WOULD_BLOCK : RES_FAIL;
}
HLE_FORCE("nnsslContextGetContextId", "ssl service (cut): fails; with the in-host services: a context ID", Result, h_nssl_CtxGetId, const void *ctx, uint64_t *id) { (void)ctx; if (!dm_onl_on() || !id) return RES_FAIL; *id = 1; return RES_OK; }
HLE_FORCE("nnsslContextDestroy", "ssl service (cut): fails; with the in-host services: nothing to free", Result, h_nssl_CtxDestroy, const void *ctx) { (void)ctx; return dm_onl_on() ? RES_OK : RES_FAIL; }
HLE_FORCE("nnsslConnectionCreate", "ssl service (cut): fails; with the in-host services: a connection", Result, h_nssl_Create, const void *conn, const void *ctx) {
    (void)ctx; if (!dm_onl_on() || !conn) return RES_FAIL;
    pthread_mutex_lock(&g_nssl_mu); int i = nssl_slot(conn); if (i < 0) i = nssl_slot(NULL);
    if (i >= 0) { memset(&g_nssl[i], 0, sizeof g_nssl[i]); g_nssl[i].obj = conn; g_nssl[i].fd = -1; }
    pthread_mutex_unlock(&g_nssl_mu);
    if (i < 0) { LOG("[RED] ssl: more than %d connections open", NSSL_MAX); return RES_FAIL; }
    return RES_OK;
}
HLE_FORCE("nnsslConnectionDestroy", "ssl service (cut): fails; with the in-host services: the connection ends (the socket stays the caller's)", Result, h_nssl_Destroy, const void *conn) {
    pthread_mutex_lock(&g_nssl_mu); int i = conn ? nssl_slot(conn) : -1; if (i >= 0) g_nssl[i].obj = NULL; pthread_mutex_unlock(&g_nssl_mu);
    return i >= 0 ? RES_OK : RES_FAIL;
}
HLE_FORCE("nnsslConnectionGetConnectionId", "ssl service (cut): fails", Result, h_nssl_GetId, const void *conn, uint64_t *id) {
    pthread_mutex_lock(&g_nssl_mu); int i = conn ? nssl_slot(conn) : -1; pthread_mutex_unlock(&g_nssl_mu);
    if (i < 0 || !id) return RES_FAIL;
    *id = (uint64_t)i + 1; return RES_OK;
}
HLE_FORCE("nnsslConnectionSetSocketDescriptor", "ssl service (cut): fails", Result, h_nssl_SetSock, const void *conn, int fd) {
    if (!dm_onl_fd(fd)) return RES_FAIL;   // only the in-host services' sockets
    pthread_mutex_lock(&g_nssl_mu); int i = conn ? nssl_slot(conn) : -1; if (i >= 0) g_nssl[i].fd = fd; pthread_mutex_unlock(&g_nssl_mu);
    return i >= 0 ? RES_OK : RES_FAIL;
}
HLE_FORCE("nnsslConnectionSetHostName", "ssl service (cut): fails", Result, h_nssl_SetHost, const void *conn, const char *name, uint32_t n) {
    pthread_mutex_lock(&g_nssl_mu); int i = conn ? nssl_slot(conn) : -1;
    if (i >= 0 && name) { if (n >= sizeof g_nssl[i].host) n = sizeof g_nssl[i].host - 1; memcpy(g_nssl[i].host, name, n); g_nssl[i].host[n] = 0; }
    pthread_mutex_unlock(&g_nssl_mu);
    return i >= 0 ? RES_OK : RES_FAIL;
}
HLE_FORCE("nnsslConnectionSetIoMode", "ssl service (cut): fails", Result, h_nssl_SetIo, const void *conn, int mode) {
    pthread_mutex_lock(&g_nssl_mu); int i = conn ? nssl_slot(conn) : -1; if (i >= 0) g_nssl[i].nonblock = mode == NSSL_NONBLOCKING; pthread_mutex_unlock(&g_nssl_mu);
    return i >= 0 ? RES_OK : RES_FAIL;
}
// Settings of the TLS the host does not speak (verification, session cache, options, the certificate buffer, the protocols offered): accepted for a connection there is
static Result nssl_known(const void *conn) { pthread_mutex_lock(&g_nssl_mu); int i = conn ? nssl_slot(conn) : -1; pthread_mutex_unlock(&g_nssl_mu); return i >= 0 ? RES_OK : RES_FAIL; }
HLE_FORCE("nnsslConnectionSetOption", "ssl service (cut): fails", Result, h_nssl_SetOpt, const void *conn) { return nssl_known(conn); }
HLE_FORCE("nnsslConnectionSetVerifyOption", "ssl service (cut): fails", Result, h_nssl_SetVerify, const void *conn) { return nssl_known(conn); }
HLE_FORCE("nnsslConnectionSetSessionCacheMode", "ssl service (cut): fails", Result, h_nssl_SetCache, const void *conn) { return nssl_known(conn); }
HLE_FORCE("nnsslConnectionSetServerCertBuffer", "ssl service (cut): fails", Result, h_nssl_SetCertBuf, const void *conn) { return nssl_known(conn); }
HLE_FORCE("nnsslConnectionSetNextAlpnProto", "ssl service (cut): fails", Result, h_nssl_SetAlpn, const void *conn) { return nssl_known(conn); }
HLE_FORCE("nnsslConnectionDoHandshakeWithCertBuffer", "ssl service (cut): fails; with the in-host services: done at once, no certificate handed back", Result, h_nssl_Handshake, const void *conn, uint32_t *cert_size, uint32_t *cert_count) {
    char host[128]; pthread_mutex_lock(&g_nssl_mu); int i = conn ? nssl_slot(conn) : -1, fd = i >= 0 ? g_nssl[i].fd : -1, done = i >= 0 && g_nssl[i].shook; if (i >= 0) memcpy(host, g_nssl[i].host, sizeof host); pthread_mutex_unlock(&g_nssl_mu);
    if (i < 0 || fd < 0) return RES_FAIL;
    if (!done && dm_onl_plain(fd, host)) { LOG("[RED] ssl: handshake on socket %d for %s: the socket is not connected to the in-host services, or bytes were sent on it before", fd, host); return RES_FAIL; }
    pthread_mutex_lock(&g_nssl_mu); if (nssl_slot(conn) == i) g_nssl[i].shook = 1; pthread_mutex_unlock(&g_nssl_mu);
    if (cert_size) *cert_size = 0; if (cert_count) *cert_count = 0;
    return RES_OK;
}
HLE_FORCE("nnsslConnectionGetNextAlpnProto", "ssl service (cut): fails; with the in-host services: HTTP/1.1, the protocol their HTTP service speaks", Result, h_nssl_GetAlpn, const void *conn, int *state, char *buf, uint32_t *len, uint32_t cap) {
    if (nssl_fd(conn, NULL) < 0 || cap < 8) return RES_FAIL;
    if (state) *state = 1; if (buf) memcpy(buf, "http/1.1", 8); if (len) *len = 8;   // state 1: negotiated
    return RES_OK;
}
SSC("nnsslConnectionGetServerCertDetail", h_nssl_CertDetail)   // no certificate to describe
HLE_FORCE("nnsslConnectionGetVerifyCertError","ssl service (cut): fails", Result, h_nssl_VerifyErr, const void *conn, uint32_t *r) { if (nssl_fd(conn, NULL) < 0) return RES_FAIL; if (r) *r = RES_OK; return RES_OK; }
HLE_FORCE("nnsslConnectionRead", "ssl service (cut): fails; with the in-host services: the socket's bytes", Result, h_nssl_Read, const void *conn, char *buf, int *out, uint32_t n) {
    int nb = 0, fd = nssl_fd(conn, &nb); if (fd < 0) return RES_FAIL;
    return nssl_io(dm_onl_recv(fd, buf, n, nb ? NSSL_MSG_DONTWAIT : 0), out);
}
HLE_FORCE("nnsslConnectionPeek", "ssl service (cut): fails; with the in-host services: the socket's bytes, left in place", Result, h_nssl_Peek, const void *conn, char *buf, int *out, uint32_t n) {
    int nb = 0, fd = nssl_fd(conn, &nb); if (fd < 0) return RES_FAIL;
    return nssl_io(dm_onl_recv(fd, buf, n, NSSL_MSG_PEEK | (nb ? NSSL_MSG_DONTWAIT : 0)), out);
}
HLE_FORCE("nnsslConnectionPending", "ssl service (cut): fails; with the in-host services: 1 while there are bytes to read", Result, h_nssl_Pending, const void *conn, int *out) {
    int fd = nssl_fd(conn, NULL); if (fd < 0) return RES_FAIL;
    char b; long r = dm_onl_recv(fd, &b, 1, NSSL_MSG_PEEK | NSSL_MSG_DONTWAIT);
    if (out) *out = r > 0; return RES_OK;
}
HLE_FORCE("nnsslConnectionWrite", "ssl service (cut): fails; with the in-host services: sent on the socket", Result, h_nssl_Write, const void *conn, const char *buf, int *out, uint32_t n) {
    int fd = nssl_fd(conn, NULL); if (fd < 0) return RES_FAIL;
    return nssl_io(dm_onl_send(fd, buf, n, 0), out);
}
