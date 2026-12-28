// eventfd unit test (hle_net.c): the counter's read / write semantics, the semaphore flag, nonblocking reads and their errno (the socket error code and the C library's),
// poll and select readiness, a poll woken by a write from another thread, fcntl's O_NONBLOCK, close, and that other descriptors are offline sockets (a poll on one reports nothing ready).
// Loopback sockets (hle_net.c): the pair libuv connects over 127.0.0.1 for a loop's wake-up (Star Fox), its bytes, order, end and errors, and that every other address and kind stays offline.
// gRPC's poller (The Legend of Zelda: Ocarina of Time) checks for an eventfd, then drains one with EAGAIN and EINTR handled as on Linux. Expected values are written by hand.
// A descriptor closed under a blocked call: hle_net.c's waits go through t_cond_timedwait, which counts them (so the test knows the other thread is in its wait) and, while g_gate is
// set, keeps the waiter there (a thread the scheduler does not run until this one has closed the descriptor and made another with its number). While g_wakes is set a wait is a wake-up
// 60 ms later with nothing changed, which a condition variable may give at any time. Its broadcasts are counted too: a wake-up nobody sends shows only as a wait that lasts its 100 ms.
// Nothing here can wait for ever: a call that should block and does not, or one nobody wakes, ends the test as a failure (block_start, watchdog). Times are checked from below only,
// but where lasting too long is the fault, and there against a bound many times what a loaded machine adds.
// hle_offline.c's overloads are compiled in as plain_<name> functions (as t_net_coop.c takes them), none registered
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>
static _Atomic int g_gate;
static int g_waits, g_wakes, g_casts;   // under the mutex of the wait
static int t_cond_timedwait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *ts) {
    g_waits++;
    if (g_wakes) { struct timespec t = {0, 60000000}; g_wakes--; nanosleep(&t, NULL); return 0; }
    int r = pthread_cond_timedwait(cv, mu, ts);
    while (atomic_load(&g_gate)) pthread_cond_wait(cv, mu);
    return r;
}
// What another thread could do at a point where a call lets go of the mutex, done there by this one: g_cut_fn runs before the call takes the mutex again.
// g_cut 1: armed for the lock after the call's next broadcast (2: that broadcast came); 4: armed for the g_cut_at-th lock from now (g_cut_n counts them); 3: it ran
static int g_cut, g_cut_at, g_cut_n; static void (*g_cut_fn)(void);
static int t_cond_broadcast(pthread_cond_t *cv) { g_casts++; if (g_cut == 1) g_cut = 2; return pthread_cond_broadcast(cv); }
static int t_mutex_lock(pthread_mutex_t *mu) { if (g_cut == 2 || (g_cut == 4 && ++g_cut_n == g_cut_at)) { g_cut = 3; g_cut_fn(); } return pthread_mutex_lock(mu); }
#define CUT_AT(k, fn) (g_cut_fn = (fn), g_cut_n = 0, g_cut_at = (k), g_cut = 4)
#define pthread_mutex_lock t_mutex_lock
#define pthread_cond_timedwait t_cond_timedwait
#define pthread_cond_broadcast t_cond_broadcast
#include "../hle.h"
#pragma push_macro("HLE_FORCE")
#pragma push_macro("HLE_FORCE_BIG")
#undef HLE_FORCE
#undef HLE_FORCE_BIG
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret plain_##cname(__VA_ARGS__)
#define HLE_FORCE_BIG(mangled, why, ret, cname, ...) static ret plain_##cname(__VA_ARGS__)
#include "../hle_offline.c"
#pragma pop_macro("HLE_FORCE_BIG")
#pragma pop_macro("HLE_FORCE")
#include "../hle_net.c"
static int g_slow = 1;   // how many times longer a sleep takes than was asked for: the slices of a poll on a loaded device
void dm_guest_sleep_ns(int64_t ns) { ns *= g_slow; struct timespec t = {ns / 1000000000, ns % 1000000000}; nanosleep(&t, NULL); }
int dm_control_read(off_t off, void *data, size_t size) { (void)off; (void)data; (void)size; return -1; }   // hle_offline.c's, not called here
void hle_bind_system_event(void *ev, int autoclear) { (void)ev; (void)autoclear; }
void dm_applet_enter(const char *name) { (void)name; }
void dm_applet_leave(void) {}
static int g_errno;
static int *errno_loc(void) { return &g_errno; }   // the guest's __errno_location
// The SDK's C library: a descriptor with its socket mark goes to the socket library with the mark taken off (hle_net.c "The C library's poll"), a file's is its own
#define MARK 0x03030000
static int marked(int fd) { return fd >= 0 && (fd & 0x7fff0000) == MARK; }
static int sdk_close(int fd) { return marked(fd) ? h_sk_Close(fd & 0xffff) : fd == 4 ? 42 : -1; }
static long sdk_read(int fd, void *b, unsigned long n) { return marked(fd) ? h_sk_Read(fd & 0xffff, b, n) : fd == 4 && b && n == 9 ? 3 : -1; }
static long sdk_write(int fd, const void *b, unsigned long n) { return marked(fd) ? h_sk_Write(fd & 0xffff, b, n) : fd == 4 && b && n == 7 ? 2 : -1; }
static int sdk_fcntl(int fd, int cmd, intptr_t arg) { return marked(fd) ? h_sk_Fcntl(fd & 0xffff, cmd, arg) : fd == 4 && cmd == 5 && arg == 0x123456789L ? 6 : -1; }
void *guest_sym(const char *name) {
    if (!strcmp(name, "read")) return (void *)sdk_read;
    if (!strcmp(name, "write")) return (void *)sdk_write;
    if (!strcmp(name, "fcntl")) return (void *)sdk_fcntl;
    if (!strcmp(name, "close")) return (void *)sdk_close;
    return !strcmp(name, "__errno_location") ? (void *)errno_loc : NULL; }
static int checks, fails;
#define CHECK(c, s) do { checks++; int ok_ = !!(c); fails += !ok_; printf("%s %s\n", ok_ ? "✓" : "✗", s); } while (0)
static int lo_open(int fd) { pthread_mutex_lock(&g_efd_mu); int r = lo_slot(fd) >= 0; pthread_mutex_unlock(&g_efd_mu); return r; }   // fd is an open loopback socket of the game's
static uint64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
static int g_wfd;
static _Atomic uint64_t g_wrote_ms;
static void *late_write(void *p) { (void)p; dm_guest_sleep_ns(50000000); h_sk_EventFdWrite(g_wfd, 3); atomic_store(&g_wrote_ms, now_ms()); return NULL; }
static void *late_send(void *p) { (void)p; dm_guest_sleep_ns(50000000); h_sk_Write(g_wfd, "w", 1); return NULL; }
static _Atomic int g_stop;
static _Atomic int g_zeros; static int eb2;
static void *busy_zero(void *p) { (void)p; do { h_sk_EventFdWrite(g_wfd, 0); atomic_fetch_add(&g_zeros, 1); dm_guest_sleep_ns(5000000); } while (!atomic_load(&g_stop)); return NULL; }   // writes that change nothing
static void *busy_write(void *p) { (void)p; do { h_sk_EventFdWrite(g_wfd, 1); dm_guest_sleep_ns(5000000); } while (!atomic_load(&g_stop)); return NULL; }   // an eventfd no poll below has in its list; one write at least, however late the thread starts
static uint8_t big[70000], back[70000];
// op: 'r'ead, 'w'rite, 'W'rite of all of big, 'a'ccept, 'e'ventfd read, 'E'ventfd write, 'p'oll and 's'elect for reading (5 s), 'P'oll with no timeout, 'q': poll for 120 ms, send'M'sg of "A" then "B" in two vectors, recv'm'sg. err: the thread's socket error code
typedef struct { int op, fd; long r; int err; char got; uint64_t v; pthread_t th; sk_pollfd pfd; uint64_t set[16]; } blocked_call;
static long block_msg(blocked_call *c);
static void *block_in(void *p) {
    blocked_call *c = p; int64_t tv[2] = {5, 0};
    if (c->op == 'M' || c->op == 'm') { c->r = block_msg(c); c->err = t_skerr; return NULL; }
    c->pfd = (sk_pollfd){c->fd, SK_POLLIN, 0}; c->set[c->fd >> 6] |= 1ull << (c->fd & 63);
    c->r = c->op == 'r' ? h_sk_Read(c->fd, &c->got, 1) : c->op == 'w' ? h_sk_Write(c->fd, "z", 1) : c->op == 'W' ? h_sk_Write(c->fd, big, sizeof big) : c->op == 'a' ? h_sk_Accept(c->fd, NULL, NULL)
         : c->op == 'e' ? h_sk_EventFdRead(c->fd, &c->v) : c->op == 'E' ? h_sk_EventFdWrite(c->fd, 1) : c->op == 'p' ? dm_sk_poll(&c->pfd, 1, 5000) : c->op == 'P' ? dm_sk_poll(&c->pfd, 1, -1) : c->op == 'q' ? dm_sk_poll(&c->pfd, 1, 120) : dm_sk_select(1024, c->set, NULL, NULL, tv);
    c->err = t_skerr; return NULL;
}
// the mixed polls as Poll calls them: with the descriptor's snapshot taken at the call
static void t_note(own_snap *s, sk_pollfd *p) { pthread_mutex_lock(&g_efd_mu); own_note(s, p->fd); pthread_mutex_unlock(&g_efd_mu); }
static const uint8_t t_own[4];   // every entry the host's own
static int t_onl_poll(sk_pollfd *p, int ms) { own_snap s = {{0}, {0}}; t_note(&s, p); return onl_mixed_poll(p, 1, ms, &s, 0, t_own); }
static int t_coop_poll(sk_pollfd *p, int ms) { own_snap s = {{0}, {0}}; t_note(&s, p); return coop_mixed_poll(NULL, p, 1, ms, &s, 0, t_own); }
static void give_up(const char *why) { printf("✗ %s\n", why); _exit(2); }
static void watchdog(int sig) { (void)sig; static const char m[] = "✗ the test did not end in 120 s: a call waits that nobody wakes\n"; if (write(1, m, sizeof m - 1)) {} _exit(2); }
static void block_start(blocked_call *c) {   // returns once the call waits
    pthread_mutex_lock(&g_efd_mu); int base = g_waits; pthread_mutex_unlock(&g_efd_mu);
    atomic_store(&g_gate, 1); pthread_create(&c->th, NULL, block_in, c);
    uint64_t t0 = now_ms();
    for (int n = base; n == base; sched_yield()) { pthread_mutex_lock(&g_efd_mu); n = g_waits; pthread_mutex_unlock(&g_efd_mu); if (now_ms() - t0 > 30000) give_up("a call that has to wait did not, in 30 s"); }
}
static void block_end(blocked_call *c) { pthread_mutex_lock(&g_efd_mu); atomic_store(&g_gate, 0); pthread_cond_broadcast(&g_efd_cv); pthread_mutex_unlock(&g_efd_mu); pthread_join(c->th, NULL); }

static void more_checks(void);
int main(void) {
    uint64_t v = 0;
    setvbuf(stdout, NULL, _IOLBF, 0); signal(SIGALRM, watchdog); alarm(120);
    // gRPC's availability check: EventFd(0, 0), then close
    int a = h_sk_EventFd(0, 0);
    CHECK(a >= 512 && a < 1024, "EventFd(0, 0) gives a descriptor below select's 1024");
    CHECK(h_nsk_Close(a) == 0, "nnsocketClose closes it");
    CHECK(h_sk_EventFdWrite(a, 1) == -1 && t_skerr == SK_EBADF && g_errno == LIBC_EBADF, "a closed eventfd: EBADF");

    // counter semantics, nonblocking (gRPC's flags 6)
    int fd = h_sk_EventFd(5, 6);
    CHECK(h_sk_EventFdRead(fd, &v) == 0 && v == 5, "read takes the initial value");
    g_errno = 0;
    CHECK(h_sk_EventFdRead(fd, &v) == -1 && t_skerr == SK_EAGAIN && g_errno == LIBC_EAGAIN, "an empty nonblocking read: EAGAIN (socket code 35, errno 11)");
    CHECK(h_sk_EventFdWrite(fd, 2) == 0 && h_sk_EventFdWrite(fd, 3) == 0, "writes add");
    CHECK(h_sk_EventFdRead(fd, &v) == 0 && v == 5, "read takes their sum and resets");
    CHECK(h_sk_EventFdWrite(fd, UINT64_MAX) == -1 && g_errno == LIBC_EINVAL, "writing 2^64-1: EINVAL");

    // semaphore flag: one at a time
    int sem = h_sk_EventFd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    CHECK(h_sk_EventFdRead(sem, &v) == 0 && v == 1 && h_sk_EventFdRead(sem, &v) == 0 && v == 1 && h_sk_EventFdRead(sem, &v) == -1, "semaphore: 1 per read, then EAGAIN");

    // poll: readable only while the counter is not zero; writable always
    sk_pollfd p[2] = {{fd, SK_POLLIN, 0}, {sem, SK_POLLIN | SK_POLLOUT, 0}};
    uint64_t t0 = now_ms();
    CHECK(dm_sk_poll(p, 2, 0) == 1 && p[0].revents == 0 && p[1].revents == SK_POLLOUT, "poll with timeout 0: nothing readable, one writable");
    CHECK(now_ms() - t0 < 2000, "a zero timeout does not wait");
    p[1].events = SK_POLLIN;
    t0 = now_ms();
    CHECK(dm_sk_poll(p, 2, 30) == 0 && now_ms() - t0 >= 30, "nothing ready: the timeout passes, 0");
    g_wfd = fd; pthread_t th; pthread_create(&th, NULL, late_write, NULL);
    t0 = now_ms();
    int got = dm_sk_poll(p, 2, 2000);
    CHECK(got == 1 && p[0].revents == SK_POLLIN && now_ms() - t0 < 1000, "a write from another thread wakes the poll");
    pthread_join(th, NULL);
    CHECK(h_sk_EventFdRead(fd, &v) == 0 && v == 3, "and its value is read");

    // select on the same descriptors
    uint64_t rset[16] = {0}, wset[16] = {0}; int64_t tv[2] = {0, 0};
    rset[fd >> 6] |= 1ull << (fd & 63); wset[sem >> 6] |= 1ull << (sem & 63);
    h_sk_EventFdWrite(fd, 1);
    CHECK(dm_sk_select(1024, rset, wset, NULL, tv) == 2 && (rset[fd >> 6] >> (fd & 63) & 1) && (wset[sem >> 6] >> (sem & 63) & 1), "select: readable and writable set");
    h_sk_EventFdRead(fd, &v);
    memset(rset, 0, sizeof rset); rset[fd >> 6] |= 1ull << (fd & 63);
    CHECK(dm_sk_select(1024, rset, NULL, NULL, tv) == 0 && !(rset[fd >> 6] >> (fd & 63) & 1), "select: an empty eventfd is cleared from the read set");

    // fcntl: O_NONBLOCK on a blocking eventfd
    int b = h_sk_EventFd(0, 0);
    CHECK(h_nsk_Fcntl(b, SK_F_GETFL, 0) == 0, "F_GETFL of a blocking eventfd: 0");
    CHECK(h_nsk_Fcntl(b, SK_F_SETFL, SK_O_NONBLOCK) == 0 && h_nsk_Fcntl(b, SK_F_GETFL, 0) == SK_O_NONBLOCK, "F_SETFL O_NONBLOCK sticks");
    CHECK(h_sk_EventFdRead(b, &v) == -1 && g_errno == LIBC_EAGAIN, "and its empty read no longer blocks");

    // a poll's timeout is the time it takes, whatever happens to descriptors it does not have
    t0 = now_ms();
    CHECK(dm_sk_poll(p, 2, 300) == 0 && now_ms() - t0 >= 300, "nothing ready for 300 ms: the poll takes all of them");
    g_wfd = b; pthread_create(&th, NULL, busy_write, NULL);
    t0 = now_ms();
    CHECK(dm_sk_poll(p, 2, 90) == 0 && now_ms() - t0 >= 90, "writes to another eventfd meanwhile do not shorten a 90 ms poll");
    atomic_store(&g_stop, 1); pthread_join(th, NULL);
    CHECK(h_sk_EventFdRead(b, &v) == 0 && v >= 1, "(and they were made)");
    // an eventfd closed under a blocked read, its number taken by a new one
    int e1 = h_sk_EventFd(0, 0);
    blocked_call ec = {'e', e1, 0, 0, 0, 0, 0};
    block_start(&ec);
    int e2 = (h_sk_Close(e1), h_sk_EventFd(9, EFD_NONBLOCK));
    block_end(&ec);
    CHECK(e2 == e1 && ec.r == -1 && ec.err == SK_EBADF && h_sk_EventFdRead(e2, &v) == 0 && v == 9, "a read blocked on an eventfd that is closed: EBADF, and the next one with its number keeps its count");
    h_sk_Close(e2);

    // loopback: the pair libuv makes for a loop's wake-up (Star Fox), in its order. g_errno starts at a value no call gives, so a cleared errno is caught as a changed one is
    sk_addr_in lo = {16, 2, 0, 0x0100007fu, {0}}, name = {0}, peer = {0}; unsigned nl = sizeof name, pl = sizeof peer; char buf[8] = {0};
    g_errno = 77;
    int ls = h_nsk_Socket(2, 1, 6), cs = h_nsk_Socket(2, 1, 6);
    CHECK(ls >= 576 && ls < 1024 && cs >= 576 && cs < 1024 && cs != ls && g_errno == 77, "offline, two TCP sockets are made (below select's 1024) and errno is untouched");
    CHECK(h_nsk_Bind(ls, &lo, 16) == 0 && h_sk_Listen(ls, 1) == 0, "bind to 127.0.0.1 port 0, listen");
    CHECK(h_nsk_GetSockName(ls, &name, &nl) == 0 && nl == 16 && name.family == 2 && name.addr == 0x0100007fu && name.port != 0, "getsockname: 127.0.0.1 and the port it was given");
    sk_pollfd lp = {ls, SK_POLLIN, -1};
    CHECK(dm_sk_poll(&lp, 1, 0) == 0 && lp.revents == 0, "a listener nobody connected to: not readable");
    CHECK(h_nsk_Fcntl(ls, SK_F_SETFL, SK_O_NONBLOCK) == 0 && h_sk_Accept(ls, NULL, NULL) == -1 && t_skerr == SK_EAGAIN && g_errno == LIBC_EAGAIN, "and its nonblocking accept: EAGAIN");
    CHECK(h_nsk_Fcntl(ls, SK_F_SETFL, 0) == 0 && h_nsk_Connect(cs, &name, 16) == 0, "connect to that port");
    CHECK(dm_sk_poll(&lp, 1, 0) == 1 && lp.revents == SK_POLLIN, "now the listener is readable");
    int as = h_sk_Accept(ls, &peer, &pl);
    nl = sizeof name;
    CHECK(as >= 576 && as != cs && as != ls && h_nsk_GetSockName(cs, &name, &nl) == 0 && peer.port == name.port && peer.addr == 0x0100007fu, "accept gives the other end, and the connecting socket's address");
    peer.port = 0; pl = sizeof peer;
    CHECK(h_nsk_GetPeerName(as, &peer, &pl) == 0 && peer.port == name.port && peer.port != 0, "getpeername agrees");
    CHECK(h_sk_Close(ls) == 0 && !lo_open(ls) && lo_open(as) && lo_open(cs), "closing the listener leaves the pair");
    int type = 0, soerr = -1; unsigned ol = sizeof type;
    CHECK(h_nsk_SetSockOpt(cs, 6, 1, &type, 4) == 0 && h_nsk_GetSockOpt(cs, 0xffff, 0x1008, &type, &ol) == 0 && type == 1 && h_nsk_GetSockOpt(cs, 0xffff, 0x1007, &soerr, &ol) == 0 && soerr == 0, "setsockopt succeeds; SO_TYPE stream, SO_ERROR none");
    CHECK(h_nsk_Fcntl(cs, SK_F_SETFL, SK_O_NONBLOCK) == 0 && h_nsk_Fcntl(cs, SK_F_GETFL, 0) == SK_O_NONBLOCK && h_nsk_Fcntl(as, SK_F_SETFL, 0x800) == 0 && h_nsk_Fcntl(as, SK_F_GETFL, 0) == 0x800, "O_NONBLOCK in either numbering, read back as set");
    g_errno = 77;
    CHECK(h_sk_Read(cs, buf, 8) == -1 && t_skerr == SK_EAGAIN && g_errno == LIBC_EAGAIN, "nothing written yet: a nonblocking read is EAGAIN");
    sk_pollfd pp[2] = {{cs, SK_POLLIN | SK_POLLOUT, 0}, {as, SK_POLLIN, 0}};
    CHECK(dm_sk_poll(pp, 2, 0) == 1 && pp[0].revents == SK_POLLOUT && pp[1].revents == 0, "poll: writable, not readable");
    CHECK(h_sk_Write(as, "ab", 2) == 2 && h_nsk_Send(as, "c", 1, 0) == 1, "the wake-up: bytes written at one end");
    pp[0].events = SK_POLLIN;
    CHECK(dm_sk_poll(pp, 2, 0) == 1 && pp[0].revents == SK_POLLIN, "make the other readable");
    CHECK(h_nsk_Recv(cs, buf, 1, SK_MSG_PEEK) == 1 && buf[0] == 'a' && h_sk_Read(cs, buf, 8) == 3 && !memcmp(buf, "abc", 3) && h_sk_Read(cs, buf, 8) == -1, "and are read there in order (a peek leaves them), then EAGAIN");
    g_wfd = as; pthread_create(&th, NULL, late_send, NULL);
    t0 = now_ms();
    CHECK(dm_sk_poll(pp, 2, 2000) == 1 && pp[0].revents == SK_POLLIN && now_ms() - t0 < 1000, "a write from another thread wakes the poll");
    pthread_join(th, NULL);
    h_nsk_Fcntl(cs, SK_F_SETFL, 0);
    CHECK(h_sk_Read(cs, buf, 8) == 1 && buf[0] == 'w', "a blocking read takes what is there");
    pthread_create(&th, NULL, late_send, NULL);
    CHECK(h_sk_Read(cs, buf, 8) == 1 && buf[0] == 'w', "or waits for it");
    pthread_join(th, NULL);
    // the C library's forms: its descriptors carry a mark over the socket library's number
    sk_pollfd mp[2] = {{cs | 0x03030000, SK_POLLIN, -1}, {-1, SK_POLLIN, -1}};
    h_sk_Write(as, "m", 1);
    CHECK(h_libc_Poll(mp, 2, 0) == 1 && mp[0].revents == SK_POLLIN && mp[0].fd == (cs | 0x03030000) && mp[1].revents == 0, "poll takes the mark off and leaves the caller's descriptors as they were");
    CHECK(h_libc_Read(cs, buf, 8) == 1 && buf[0] == 'm' && h_libc_Write(cs, "x", 1) == 1 && h_libc_Fcntl(cs, SK_F_GETFL, 0) == 0, "POSIX read, write and fcntl find the socket");
    // more than the buffer holds, across its wrap
    for (int i = 0; i < 70000; i++) big[i] = (uint8_t)(i * 7 + 1);
    h_sk_Read(as, buf, 8); h_sk_Write(cs, "0123456", 7); h_sk_Read(as, buf, 7);   // moves the start of the ring the big write goes to
    h_nsk_Fcntl(cs, SK_F_SETFL, SK_O_NONBLOCK);
    g_errno = 77;
    CHECK(h_sk_Write(cs, big, 70000) == 65536 && h_sk_Write(cs, big, 1) == -1 && t_skerr == SK_EAGAIN && g_errno == LIBC_EAGAIN, "a nonblocking write takes what fits (65,536 bytes), then EAGAIN");
    pp[0].events = SK_POLLOUT;
    CHECK(dm_sk_poll(pp, 1, 0) == 0, "and a full socket is not writable");
    CHECK(h_sk_Read(as, back, 70000) == 65536 && !memcmp(back, big, 65536), "all of it arrives in order");
    // select, and the calls that say not to wait
    h_sk_Write(cs, "s", 1);
    memset(rset, 0, sizeof rset); memset(wset, 0, sizeof wset); uint64_t eset[16] = {0};
    rset[as >> 6] |= 1ull << (as & 63); rset[cs >> 6] |= 1ull << (cs & 63); wset[as >> 6] |= 1ull << (as & 63); eset[as >> 6] |= 1ull << (as & 63);
    CHECK(dm_sk_select(1024, rset, wset, eset, tv) == 2 && (rset[as >> 6] >> (as & 63) & 1) && !(rset[cs >> 6] >> (cs & 63) & 1) && (wset[as >> 6] >> (as & 63) & 1) && !(eset[as >> 6] >> (as & 63) & 1), "select: one end readable and writable, the other not readable, no exception");
    h_sk_Read(as, buf, 8);
    h_nsk_Fcntl(cs, SK_F_SETFL, 0);
    g_errno = 77;
    CHECK(h_nsk_Recv(cs, buf, 8, SK_MSG_DONTWAIT) == -1 && t_skerr == SK_EAGAIN && g_errno == LIBC_EAGAIN, "MSG_DONTWAIT on a blocking socket: EAGAIN");
    int nb = h_nsk_Socket(2, 1 | SK_SOCK_NONBLOCK, 0);
    CHECK(h_nsk_Fcntl(nb, SK_F_GETFL, 0) == SK_O_NONBLOCK && h_sk_Close(nb) == 0, "SOCK_NONBLOCK makes it nonblocking");
    static sk_pollfd many[300]; for (int i = 0; i < 300; i++) many[i] = (sk_pollfd){-1, SK_POLLIN, -1};
    many[299] = (sk_pollfd){as | 0x03030000, SK_POLLOUT, -1};
    CHECK(h_libc_Poll(many, 300, 0) == 1 && many[299].revents == SK_POLLOUT && many[0].revents == 0, "a long poll list has its marks taken off too");
    // shutdown of the reading side: what waited is dropped, as is what the other end sends from then on, which that end is not told
    h_sk_Write(as, "q", 1);
    CHECK(h_sk_Shutdown21(cs, 0) == 0 && h_sk_Read(cs, buf, 8) == 0, "shutdown of the reading side: a read gives 0");
    pp[0].events = SK_POLLIN;
    CHECK(h_sk_Write(as, "r", 1) == 1 && h_sk_Read(cs, buf, 8) == 0 && dm_sk_poll(pp, 1, 0) == 1 && pp[0].revents == SK_POLLIN, "and still 0 after the other end wrote more (its write succeeds); readable, as at any end");
    CHECK(h_sk_Write(cs, "k", 1) == 1 && h_sk_Read(as, buf, 8) == 1 && buf[0] == 'k', "its writing side is still open");
    g_errno = 77;
    CHECK(h_sk_Shutdown21(cs, 3) == -1 && t_skerr == SK_EINVAL && g_errno == LIBC_EINVAL, "shutdown of neither side: EINVAL");
    // the end
    g_errno = 77;
    CHECK(h_sk_Shutdown21(cs, 1) == 0 && h_sk_Read(as, buf, 8) == 0 && h_sk_Write(cs, "x", 1) == -1 && g_errno == 32, "shutdown of the writing side: the other end reads 0, and a later write is EPIPE");
    CHECK(h_sk_Close(cs) == 0, "close one end");
    pp[1].events = SK_POLLIN | SK_POLLOUT;
    g_errno = 77;
    CHECK(dm_sk_poll(pp + 1, 1, 0) == 1 && pp[1].revents == (SK_POLLIN | SK_POLLOUT | SK_POLLHUP) && h_sk_Read(as, buf, 8) == 0 && h_sk_Write(as, "x", 1) == -1 && t_skerr == 32 && g_errno == 32, "the other: readable and writable (neither waits) with POLLHUP, reads 0, a write is EPIPE");
    CHECK(h_libc_Close(as) == 0 && !lo_open(as) && h_sk_Close(as) == -1, "POSIX close retires it");
    // only 127.0.0.1: anything else is the offline answer
    sk_addr_in any = {16, 2, 0, 0, {0}}, far = {16, 2, 0x5000, 0x08080808u, {0}}, none = {16, 2, 0x0100, 0x0100007fu, {0}};
    int os = h_nsk_Socket(2, 1, 0);
    g_errno = 0; t_skerr = 0;
    CHECK(h_nsk_Bind(os, &any, 16) == -1 && t_skerr == SK_ENETDOWN && g_errno == 100, "bind to every interface: ENETDOWN");
    g_errno = 0; t_skerr = 0;
    CHECK(h_sk_Listen(os, 1) == -1 && t_skerr == SK_ENETDOWN && g_errno == 100, "listen without a loopback address: ENETDOWN");
    g_errno = 0; t_skerr = 0;
    CHECK(h_nsk_Connect(os, &far, 16) == -1 && t_skerr == SK_ENETDOWN && g_errno == 100, "connect to another host: ENETDOWN");
    CHECK(h_nsk_Connect(os, &none, 16) == -1 && t_skerr == 61 && g_errno == 111, "connect to a loopback port nobody listens on: ECONNREFUSED");
    CHECK(h_sk_Read(os, buf, 8) == -1 && t_skerr == 57 && g_errno == 107 && h_nsk_GetPeerName(os, &peer, &pl) == -1 && g_errno == 107, "read and getpeername before a connection: ENOTCONN");
    int l2 = h_nsk_Socket(2, 1, 0), c2 = h_nsk_Socket(2, 1, 0), c3 = h_nsk_Socket(2, 1, 0);
    nl = sizeof name;
    h_nsk_Bind(l2, &lo, 16); h_sk_Listen(l2, 4); h_nsk_GetSockName(l2, &name, &nl);
    CHECK(h_nsk_Bind(os, &name, 16) == -1 && t_skerr == 48 && g_errno == 98, "bind to a port in use: EADDRINUSE");
    CHECK(h_nsk_Connect(c2, &name, 16) == 0 && h_nsk_Connect(c3, &name, 16) == 0 && h_nsk_Connect(c2, &name, 16) == -1 && g_errno == 106, "two connections wait for accept; a second connect is EISCONN");
    h_sk_Write(c2, "2", 1); h_sk_Write(c3, "3", 1);
    int a2 = h_sk_Accept(l2, NULL, NULL);
    CHECK(a2 >= 576 && h_sk_Read(a2, buf, 8) == 1 && buf[0] == '2', "accept takes them in the order they connected, with what was written meanwhile");
    CHECK(h_sk_Close(l2) == 0 && h_sk_Read(c3, buf, 8) == 0 && h_sk_Close(a2) == 0 && h_sk_Close(c2) == 0 && h_sk_Close(c3) == 0 && h_sk_Close(os) == 0, "a closed listener ends the connection nobody accepted");
    int left = 0; for (int i = 576; i < 640; i++) left += lo_open(i);
    CHECK(left == 0, "no loopback socket is left open");
    int made = 0, last = 0; g_errno = 77;
    for (int i = 0; i < 65; i++) { last = h_nsk_Socket(2, 1, 0); made += last >= 0; }
    CHECK(made == 64 && last == -1 && t_skerr == 24 && g_errno == 24, "64 at once; the 65th is EMFILE");
    for (int i = 576; i < 640; i++) h_sk_Close(i);
    // a socket closed under a blocked call, its number taken by a new one: the call fails and the new socket is left alone
    int bl = h_nsk_Socket(2, 1, 0), bc = h_nsk_Socket(2, 1, 0);
    nl = sizeof name;
    h_nsk_Bind(bl, &lo, 16); h_sk_Listen(bl, 4); h_nsk_GetSockName(bl, &name, &nl); h_nsk_Connect(bc, &name, 16);
    h_sk_Accept(bl, NULL, NULL);
    blocked_call rc = {'r', bc, 0, 0, 0, 0, 0};
    block_start(&rc);
    int bc2 = (h_sk_Close(bc), h_nsk_Socket(2, 1, 0));
    h_nsk_Connect(bc2, &name, 16);
    int ba2 = h_sk_Accept(bl, NULL, NULL);
    h_sk_Write(ba2, "n", 1);
    block_end(&rc);
    CHECK(bc2 == bc && rc.r == -1 && rc.err == SK_EBADF && h_nsk_Recv(bc2, buf, 8, SK_MSG_DONTWAIT) == 1 && buf[0] == 'n', "a read blocked on a socket that is closed: EBADF, and the next socket with its number keeps its byte");
    h_nsk_Fcntl(bc2, SK_F_SETFL, SK_O_NONBLOCK); h_sk_Write(bc2, big, 70000); h_nsk_Fcntl(bc2, SK_F_SETFL, 0);   // full: a write waits
    blocked_call wc = {'w', bc2, 0, 0, 0, 0, 0};
    block_start(&wc);
    int bc3 = (h_sk_Close(bc2), h_nsk_Socket(2, 1, 0));
    h_nsk_Connect(bc3, &name, 16);
    int ba3 = h_sk_Accept(bl, NULL, NULL);
    block_end(&wc);
    g_errno = 77;
    CHECK(bc3 == bc && wc.r == -1 && wc.err == SK_EBADF && h_nsk_Recv(ba3, buf, 8, SK_MSG_DONTWAIT) == -1 && g_errno == LIBC_EAGAIN, "a write blocked on one: EBADF, and nothing is written to the next");
    blocked_call ac = {'a', bl, 0, 0, 0, 0, 0};
    block_start(&ac);
    int bl2 = (h_sk_Close(bl), h_nsk_Socket(2, 1 | SK_SOCK_NONBLOCK, 0)), bc4 = h_nsk_Socket(2, 1, 0);
    nl = sizeof name;
    h_nsk_Bind(bl2, &lo, 16); h_sk_Listen(bl2, 4); h_nsk_GetSockName(bl2, &name, &nl); h_nsk_Connect(bc4, &name, 16);
    block_end(&ac);
    CHECK(bl2 == bl && ac.r == -1 && ac.err == SK_EBADF && h_sk_Accept(bl2, NULL, NULL) >= 576, "an accept blocked on a listener that is closed: EBADF, and the next listener keeps its connection");
    for (int i = 576; i < 640; i++) h_sk_Close(i);

    // everything else stays offline
    g_errno = 0; t_skerr = 0;
    CHECK(h_nsk_Socket(2, 2, 0) == -1 && t_skerr == SK_ENETDOWN && g_errno == 100, "a UDP socket: still ENETDOWN, in errno too");
    g_errno = 0; t_skerr = 0;
    CHECK(h_nsk_Socket(2, 1, 17) == -1 && t_skerr == SK_ENETDOWN && g_errno == 100 && !lo_open(576), "a stream socket of a protocol that is not TCP (UDP's number): none is made, ENETDOWN");
    g_errno = 0; t_skerr = 0;
    CHECK(h_nsk_Socket(28, 1, 0) == -1 && t_skerr == SK_ENETDOWN && g_errno == 100, "and an IPv6 one");
    sk_pollfd other = {7, SK_POLLIN, 0};
    other.revents = -1;
    CHECK(dm_sk_poll(&other, 1, 0) == 0 && other.revents == 0, "poll on a descriptor the host never made: nothing ready at the timeout (Star Fox)");
    h_sk_EventFdWrite(fd, 1);
    sk_pollfd mixed[2] = {{7, SK_POLLIN, -1}, {fd, SK_POLLIN, 0}};
    CHECK(dm_sk_poll(mixed, 2, 0) == 1 && mixed[0].revents == 0 && mixed[1].revents == SK_POLLIN, "with an eventfd beside it: only the eventfd is ready");
    h_sk_EventFdRead(fd, &v);
    CHECK(h_sk_Close(7) == -1, "close of one: fails");
    h_sk_Close(fd); h_sk_Close(sem); h_sk_Close(b);
    int host = h_sk_EventFd(0, 0);
    CHECK(h_libc_Read(4, &v, 9) == 3 && h_libc_Write(4, &v, 7) == 2, "SDK read and write keep their arguments");
    CHECK(h_libc_Fcntl(4, 5, 0x123456789L) == 6, "SDK fcntl keeps the entire third argument");
    g_errno = 0;
    CHECK(!h_sk_GetHostEnt21("offline") && g_errno == 100, "offline resolution also sets guest errno");
    CHECK(h_libc_Close(4) == 42, "a file close reaches the SDK");
    CHECK(h_libc_Fcntl(host, SK_F_SETFL, 0x800) == 0 && h_libc_Fcntl(host, SK_F_GETFL, 0) == 0x800, "POSIX fcntl finds the eventfd");
    CHECK(h_libc_Read(host, &v, 8) == -1 && g_errno == 11, "POSIX read sets EAGAIN");
    v = 7;
    CHECK(h_libc_Write(host, &v, 7) == -1 && g_errno == 22, "short POSIX write");
    CHECK(h_libc_Write(host, &v, 8) == 8, "POSIX write adds the counter");
    v = 0;
    CHECK(h_libc_Read(host, &v, 8) == 8 && v == 7, "POSIX read takes the counter");
    CHECK(h_libc_Close(host) == 0 && !sk_owns_open(host), "POSIX close retires the counter");
    CHECK(sk_fail() == -1 && g_errno == 100 && t_skerr == 50, "offline socket errors reach libc and BSD");
    more_checks();
    printf("eventfd: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

// ---------- what a review found by attacking the loopback sockets (each check failed before its fix), and what no check above would miss if it broke ----------
static const sk_addr_in t_lo = {16, 2, 0, 0x0100007fu, {0}};
static int t_listener(sk_addr_in *name) { unsigned nl = sizeof *name; int l = h_nsk_Socket(2, 1, 0); h_nsk_Bind(l, &t_lo, 16); h_sk_Listen(l, 8); h_nsk_GetSockName(l, name, &nl); return l; }
static int t_pair(int l, const sk_addr_in *name, int *accepted) { int c = h_nsk_Socket(2, 1, 0); h_nsk_Connect(c, name, 16); *accepted = h_sk_Accept(l, NULL, NULL); return c; }
static void close_all(void) { for (int i = 576; i < 640; i++) h_sk_Close(i); }
static int bit(const uint64_t *s, int fd) { return (int)(s[fd >> 6] >> (fd & 63) & 1); }
static uint64_t g_set[16];
static uint64_t *only(int fd) { memset(g_set, 0, sizeof g_set); g_set[fd >> 6] |= 1ull << (fd & 63); return g_set; }
static int casts(void) { pthread_mutex_lock(&g_efd_mu); int n = g_casts; pthread_mutex_unlock(&g_efd_mu); return n; }
static int g_late_ms;
static void *later_send(void *p) { (void)p; dm_guest_sleep_ns(g_late_ms * 1000000ll); h_sk_Write(g_wfd, "w", 1); return NULL; }
// both error codes are set to a value no call gives first, so one a call leaves alone is caught
#define FAILS(call, sk, libc) (g_errno = 77, t_skerr = 77, (call) == -1 && t_skerr == (sk) && g_errno == (libc))
#define BADF(call) FAILS(call, SK_EBADF, LIBC_EBADF)
#define STALE(call) (dm_sk_seterr(SK_EAGAIN), (call) == -1 && plain_h_sk_Errno() == SK_ENETDOWN)   // GetLastErrno after a failure that follows an EAGAIN
typedef struct { void *base; uint64_t len; } t_iovec;
typedef struct { void *name; uint32_t namelen; t_iovec *iov; int32_t iovlen; void *control; uint32_t controllen; int32_t flags; } t_msghdr;   // BSD msghdr
static struct { int fd, l, c2, a2; const sk_addr_in *name; } g_cutc;   // cut_now: what another thread could do there, close the socket and make the next pair, whose first socket takes the number
static int t_pair(int l, const sk_addr_in *name, int *accepted);
static void cut_now(void) { h_sk_Close(g_cutc.fd); g_cutc.c2 = t_pair(g_cutc.l, g_cutc.name, &g_cutc.a2); }
static void cut_feed(void) { cut_now(); h_sk_Write(g_cutc.a2, "r", 1); }   // and the socket that took the number has a byte to read
static int g_cute, g_cute2, g_wfd2;
static void cut_write2(void) { h_sk_EventFdWrite(g_wfd, 1); h_sk_EventFdWrite(g_wfd2, 1); }   // two eventfds written one after the other
static void cut_efd(void) { h_sk_Close(g_cute); g_cute2 = h_sk_EventFd(17, EFD_NONBLOCK); }   // an eventfd closed, the next one with its number holds 17 and does not block
static long block_msg(blocked_call *c) {
    t_iovec two[2] = {{"A", 1}, {"B", 1}}, one = {&c->got, 1}; t_msghdr sm = {NULL, 0, two, 2, NULL, 0, 0}, rm = {NULL, 0, &one, 1, NULL, 0, 0};
    return c->op == 'M' ? plain_h_c_sk_SendMsg(c->fd, &sm, 0) : plain_h_c_sk_RecvMsg(c->fd, &rm, 0);
}

static void more_checks(void) {
    sk_addr_in name, pn = {0}; unsigned pl = sizeof pn; char buf[16]; uint64_t v = 0, t0; int a, a2, r; int64_t tv0[2] = {0, 0}; pthread_t th;
    int l = t_listener(&name), c = t_pair(l, &name, &a);

    // a descriptor closed under a poll or a select: the poll waits on the socket it was called with, not on whatever has its number
    blocked_call pc = {.op = 'p', .fd = c};
    block_start(&pc);
    int c2 = (h_sk_Close(c), t_pair(l, &name, &a2));
    h_sk_Write(a2, "n", 1);
    block_end(&pc);
    CHECK(c2 == c && pc.r == 1 && pc.pfd.revents == SK_POLLNVAL, "a poll blocked on a socket that is closed: POLLNVAL, though the next socket with its number has a byte to read");
    h_sk_Read(c2, buf, 8);
    blocked_call pq = {.op = 'p', .fd = c2};
    block_start(&pq); h_sk_Close(c2); block_end(&pq);
    CHECK(pq.r == 1 && pq.pfd.revents == SK_POLLNVAL, "and with nobody taking its number: POLLNVAL too, not its whole timeout and 0");
    int e = h_sk_EventFd(0, 0);
    blocked_call pe = {.op = 'p', .fd = e};
    block_start(&pe); int e2 = (h_sk_Close(e), h_sk_EventFd(5, 0)); block_end(&pe);
    CHECK(e2 == e && pe.r == 1 && pe.pfd.revents == SK_POLLNVAL, "a poll blocked on an eventfd that is closed: POLLNVAL, not the count of the next one with its number");
    h_sk_EventFdRead(e2, &v);
    blocked_call se = {.op = 's', .fd = e2};
    block_start(&se); int e3 = (h_sk_Close(e2), h_sk_EventFd(5, 0)); block_end(&se);
    CHECK(e3 == e && se.r == -1 && se.err == SK_EBADF && bit(se.set, e), "a select blocked on one: EBADF, its set left as it was");
    h_sk_Close(e3);
    e = h_sk_EventFd(0, 0);   // an endless poll is told of the close too (it gave 0 after its quiet slice)
    blocked_call pw = {.op = 'P', .fd = e};
    block_start(&pw); pthread_mutex_lock(&g_efd_mu); int c0 = g_casts; pthread_mutex_unlock(&g_efd_mu);
    h_sk_Close(e);
    pthread_mutex_lock(&g_efd_mu); int c1 = g_casts; pthread_mutex_unlock(&g_efd_mu); block_end(&pw);
    CHECK(c1 > c0 && pw.r == 1 && pw.pfd.revents == SK_POLLNVAL, "closing an eventfd wakes the polls that list it: an endless one reports POLLNVAL, not 0");
    {   // SendMsg and RecvMsg are one call on one socket: closed between two vectors, or under the wait, they do not go on with the socket that took the number
        sk_addr_in mn; int ma, ma2, ml = t_listener(&mn), mc = t_pair(ml, &mn, &ma);
        static char fill[65535]; char two[2] = {0};
        h_sk_Write(mc, fill, sizeof fill);   // room for one byte: the first vector goes, the second waits
        blocked_call ms = {.op = 'M', .fd = mc};
        block_start(&ms); int mc2 = (h_sk_Close(mc), t_pair(ml, &mn, &ma2)); block_end(&ms);
        h_nsk_Fcntl(ma2, SK_F_SETFL, 0x800);
        CHECK(mc2 == mc && ms.r == 1 && h_sk_Read(ma2, two, 1) == -1 && h_sk_Read(ma, fill, sizeof fill) == 65535 && h_sk_Read(ma, two, 2) == 1 && two[0] == 'A',
              "a SendMsg whose socket is closed between two vectors: the count of the first, and the second does not reach the connection that has its number now");
        h_sk_Close(mc2); h_sk_Close(ma); h_sk_Close(ma2);
        int xa, xc = t_pair(ml, &mn, &xa); blocked_call mm = {.op = 'M', .fd = xc};   // and with nothing to wait for: the close comes wherever the call lets go of the mutex after its first vector
        g_cutc.fd = xc; g_cutc.l = ml; g_cutc.name = &mn; g_cutc.c2 = g_cutc.a2 = -1; g_cut_fn = cut_now; g_cut = 1;
        long sent = block_msg(&mm); int cut = g_cut; g_cut = 0;
        if (cut == 3) h_nsk_Fcntl(g_cutc.a2, SK_F_SETFL, 0x800);
        CHECK(sent == 2 && (cut == 2 || h_sk_Read(g_cutc.a2, two, 1) == -1) && h_sk_Read(xa, two, 2) == 2 && two[0] == 'A' && two[1] == 'B',
              "a SendMsg of two vectors gives nobody the time to close its socket between them: both bytes reach the one it was called on (the second went to the next socket with its number)");
        h_sk_Close(xa); if (cut == 3) { h_sk_Close(g_cutc.c2); h_sk_Close(g_cutc.a2); } else h_sk_Close(xc);
        mc2 = t_pair(ml, &mn, &ma2); ma = -1;
        blocked_call mr = {.op = 'm', .fd = ma2};
        h_nsk_Fcntl(ma2, SK_F_SETFL, 0);
        block_start(&mr); int ma3, mc3 = (h_sk_Close(ma2), t_pair(ml, &mn, &ma3)); h_sk_Write(ma3, "n", 1); block_end(&mr);
        CHECK(mc3 == ma2 && mr.r == -1 && mr.err == SK_EBADF && h_sk_Read(mc3, two, 1) == 1 && two[0] == 'n', "a RecvMsg whose socket is closed under its wait: EBADF, the byte of the next socket with its number is still there");
        h_sk_Close(mc2); h_sk_Close(mc3); h_sk_Close(ma3); h_sk_Close(ml);
    }
    {   // one look at each descriptor a call is given: what takes its number afterwards is not the call's
        sk_addr_in sn; int sa, sl = t_listener(&sn), sc = t_pair(sl, &sn, &sa); int64_t t1[2] = {0, 200000}; uint64_t ev = 0, three = 3;
        g_cutc.fd = sc; g_cutc.l = sl; g_cutc.name = &sn; g_cutc.c2 = g_cutc.a2 = -1; CUT_AT(2, cut_feed);
        r = dm_sk_select(1024, only(sc), NULL, NULL, t1); int cut = g_cut, serr = t_skerr; g_cut = 0;
        CHECK(cut == 3 && g_cutc.c2 == sc && r == -1 && serr == SK_EBADF && bit(g_set, sc), "a select whose socket is closed after it checked its sets: EBADF, sets untouched, though the next socket with its number is readable");
        h_sk_Close(g_cutc.c2); h_sk_Close(g_cutc.a2); h_sk_Close(sa);
        g_cute = h_sk_EventFd(0, 0); CUT_AT(2, cut_efd);
        r = dm_sk_select(1024, only(g_cute), NULL, NULL, t1); cut = g_cut; serr = t_skerr; g_cut = 0;
        CHECK(cut == 3 && g_cute2 == g_cute && r == -1 && serr == SK_EBADF && bit(g_set, g_cute), "so with an eventfd");
        h_sk_Close(g_cute2);
        // the C library's calls on an eventfd take the mutex once: nothing can come between asking whether it is open and the operation
        g_cute = h_sk_EventFd(5, 0); CUT_AT(2, cut_efd);
        long lr = h_libc_Read(g_cute, &ev, 8); int n1 = g_cut_n, c1 = g_cut;
        CUT_AT(2, cut_efd); long lw = h_libc_Write(g_cute, &three, 8); int n2 = g_cut_n, c2x = g_cut;
        CUT_AT(2, cut_efd); int lf = h_libc_Fcntl(g_cute, SK_F_SETFL, 0x800); int n3 = g_cut_n, c3 = g_cut;
        g_cut = 0; uint64_t back3 = 0; int gf = h_libc_Fcntl(g_cute, SK_F_GETFL, 0), rb = h_sk_EventFdRead(g_cute, &back3);
        CUT_AT(2, cut_efd); int lc = h_libc_Close(g_cute); int n4 = g_cut_n, c4 = g_cut; g_cut = 0;
        CHECK(lr == 8 && ev == 5 && n1 == 1 && c1 == 4 && lw == 8 && n2 == 1 && c2x == 4 && lf == 0 && n3 == 1 && c3 == 4 && gf == 0x800 && rb == 0 && back3 == 3 && lc == 0 && n4 == 1 && c4 == 4 && !sk_owns_open(g_cute),
              "POSIX read, write, fcntl and close of an eventfd look at it once (the next eventfd with its number had its 17 read, 3 added, its flag cleared, itself closed)");
        // a game's events are never the host's: every mask reports the hang-up
        sc = t_pair(sl, &sn, &sa); h_sk_Close(sa); int nohup = 0;
        for (int m = 0; m < 65536; m++) { sk_pollfd mp = {sc, (int16_t)m, 0}; nohup += !(dm_sk_poll(&mp, 1, 0) == 1 && (mp.revents & SK_POLLHUP)); }
        CHECK(!nohup, "a poll of a hung-up socket reports POLLHUP whatever its events: all 65,536 masks");
        h_sk_Close(sc);
        // an endless poll whose descriptor is closed after its 100 ms passed, before the thread runs again, still reports it
        sc = t_pair(sl, &sn, &sa);
        blocked_call lp = {.op = 'P', .fd = sc};
        block_start(&lp); dm_guest_sleep_ns(150000000); h_sk_Close(sc); block_end(&lp);
        CHECK(lp.r == 1 && lp.pfd.revents == SK_POLLNVAL, "an endless poll looks at its socket again before it gives the timeout's 0: closed by then, POLLNVAL");
        g_cute = h_sk_EventFd(0, 0);
        blocked_call le = {.op = 'P', .fd = g_cute};
        block_start(&le); dm_guest_sleep_ns(150000000); h_sk_Close(g_cute); block_end(&le);
        CHECK(le.r == 1 && le.pfd.revents == SK_POLLNVAL, "so with an eventfd");
        // so a timed one at its deadline
        g_cute = h_sk_EventFd(0, 0);
        blocked_call lq = {.op = 'q', .fd = g_cute};
        block_start(&lq); dm_guest_sleep_ns(200000000); h_sk_Close(g_cute); block_end(&lq);
        CHECK(lq.r == 1 && lq.pfd.revents == SK_POLLNVAL, "and a timed poll looks once more when its time is up");
        // Close and Fcntl of a socket take the mutex once as well
        h_sk_Close(sa); sc = t_pair(sl, &sn, &sa);
        g_cutc.fd = sc; g_cutc.c2 = g_cutc.a2 = -1; CUT_AT(2, cut_now);
        int kf = h_sk_Fcntl(sc, SK_F_SETFL, SK_O_NONBLOCK), kn1 = g_cut_n, kc1 = g_cut;
        CUT_AT(2, cut_now); int lkf = h_libc_Fcntl(sc, SK_F_GETFL, 0), kn2 = g_cut_n, kc2 = g_cut;
        CUT_AT(2, cut_now); int kcl = h_libc_Close(sc), kn3 = g_cut_n, kc3 = g_cut;
        CUT_AT(2, cut_now); int kcl2 = h_sk_Close(sa), kn4 = g_cut_n, kc4 = g_cut; g_cut = 0;
        CHECK(kf == 0 && kn1 == 1 && kc1 == 4 && lkf == 0x800 && kn2 == 1 && kc2 == 4 && kcl == 0 && kn3 == 1 && kc3 == 4 && kcl2 == 0 && kn4 == 1 && kc4 == 4, "Fcntl and Close of a socket, the socket library's and POSIX: one look each");
        // the mixed polls: Select's snapshot and its quiet hang-up hold there, and a pass reports one state of the host's descriptors
        int ea = h_sk_EventFd(0, 0), eb = h_sk_EventFd(0, 0); sc = t_pair(sl, &sn, &sa);
        own_snap ms1 = {{0}, {0}}; sk_pollfd mp = {sc, SK_POLLIN, 0};
        t_note(&ms1, &mp); g_cutc.fd = sc; cut_feed();   // closed and its number taken, with a byte to read, after the snapshot
        int o1 = onl_mixed_poll(&mp, 1, 0, &ms1, 1, t_own), o1r = mp.revents, q1 = coop_mixed_poll(NULL, &mp, 1, 0, &ms1, 1, t_own), q1r = mp.revents;
        CHECK(g_cutc.c2 == sc && o1 == 1 && o1r == SK_POLLNVAL && q1 == 1 && q1r == SK_POLLNVAL, "a mixed poll waits on the snapshot it is given: a socket closed since reports POLLNVAL, not the byte of the next one with its number");
        h_sk_Close(g_cutc.a2); mp = (sk_pollfd){g_cutc.c2, 0, 0}; own_snap ms2 = {{0}, {0}}; t_note(&ms2, &mp);
        int o2 = onl_mixed_poll(&mp, 1, 0, &ms2, 1, t_own), o2r = mp.revents, q2 = coop_mixed_poll(NULL, &mp, 1, 0, &ms2, 1, t_own), q2r = mp.revents, o3 = onl_mixed_poll(&mp, 1, 0, &ms2, 0, t_own);
        CHECK(o2 == 0 && !o2r && q2 == 0 && !q2r && o3 == 1 && mp.revents == SK_POLLHUP, "and for Select keeps a hang-up to itself there too (for Poll it reports it)");
        h_sk_Close(g_cutc.c2); h_sk_Close(sa);
        sk_pollfd two[2] = {{ea, SK_POLLIN, 0}, {eb, SK_POLLIN, 0}}; own_snap ms3 = {{0}, {0}}; t_note(&ms3, &two[0]); t_note(&ms3, &two[1]);
        g_cute = -1; g_wfd = ea; g_wfd2 = eb; CUT_AT(2, cut_write2);
        int o4 = onl_mixed_poll(two, 2, 0, &ms3, 0, t_own), o4a = two[0].revents, o4b = two[1].revents, o4c = g_cut; g_cut = 0;
        CHECK(o4c == 4 && o4 == 0 && !o4a && !o4b, "a pass of a mixed poll takes the mutex once for all the host's descriptors: no write can fall between two of them");
        h_sk_Close(ea); h_sk_Close(eb);
        // every write and read of an eventfd wakes the waiters
        ea = h_sk_EventFd(0, 0); pthread_mutex_lock(&g_efd_mu); int k0 = g_casts; pthread_mutex_unlock(&g_efd_mu);
        h_sk_EventFdWrite(ea, 2); pthread_mutex_lock(&g_efd_mu); int k1 = g_casts; pthread_mutex_unlock(&g_efd_mu);
        h_sk_EventFdRead(ea, &ev); pthread_mutex_lock(&g_efd_mu); int k2 = g_casts; pthread_mutex_unlock(&g_efd_mu);
        CHECK(k1 == k0 + 1 && k2 == k1 + 1, "an eventfd's write and read each wake the waiters");
        // and only a change does: calls that succeed and change nothing leave the change count, so an endless Poll elsewhere keeps its 100 ms
        {
            sk_addr_in qn; int qa, ql = t_listener(&qn), qc = t_pair(ql, &qn, &qa); char qb[2]; t_iovec qv = {qb, 0}; t_msghdr qm = {NULL, 0, &qv, 1, NULL, 0, 0};
            h_sk_Write(qc, "p", 1); h_sk_Shutdown21(qa, 2);   // qa reads no more and writes no more; qc is whole
            pthread_mutex_lock(&g_efd_mu); uint64_t g0 = g_efd_changes; int q0 = g_casts; pthread_mutex_unlock(&g_efd_mu);
            int z1 = h_sk_EventFdWrite(ea, 0), z2 = h_sk_Shutdown21(qa, 1), z3 = h_sk_Shutdown21(qa, 0), z4 = h_sk_Shutdown21(qa, 2);
            long z5 = h_sk_Write(qc, qb, 0), z6 = h_sk_Read(qa, qb, 0), z7 = h_sk_Recv(qa, qb, 0, SK_MSG_PEEK), z8 = plain_h_c_sk_SendMsg(qc, &qm, 0), z9 = h_sk_Write(qc, "dropped", 7);
            int z10 = h_nsk_Fcntl(qa, SK_F_SETFL, 0), z11 = h_nsk_Fcntl(ea, SK_F_GETFL, 0);
            pthread_mutex_lock(&g_efd_mu); uint64_t g1 = g_efd_changes; int q1 = g_casts; pthread_mutex_unlock(&g_efd_mu);
            CHECK(!z1 && !z2 && !z3 && !z4 && !z5 && !z6 && !z7 && !z8 && z9 == 7 && !z10 && z11 >= 0 && g1 == g0 && q1 == q0,
                  "a write of 0 to an eventfd, a shutdown of a side already shut, a send or a read of no bytes, a peek, bytes dropped at an end that reads no more: success, and no change counted");
            int z12 = h_sk_Shutdown21(qc, 2), z13 = h_sk_Shutdown21(qc, 2);   // the other end, whole until now: one change, and none the second time
            pthread_mutex_lock(&g_efd_mu); uint64_t g2 = g_efd_changes; pthread_mutex_unlock(&g_efd_mu);
            CHECK(!z12 && !z13 && g2 == g1 + 1, "a shutdown that does shut a side is one, once");
            sk_pollfd idle = {ea, SK_POLLIN, 0}; g_wfd = eb2 = h_sk_EventFd(0, 0); atomic_store(&g_stop, 0); pthread_t zt; pthread_create(&zt, NULL, busy_zero, NULL);
            uint64_t zs = now_ms(); int zr = dm_sk_poll(&idle, 1, -1); uint64_t zd = now_ms() - zs; atomic_store(&g_stop, 1); pthread_join(zt, NULL);
            CHECK(zr == 0 && zd < 2000 && atomic_load(&g_zeros) >= 1, "an endless poll returns while another thread writes 0 to an eventfd every 5 ms (it never did)");
            h_sk_Close(eb2); h_sk_Close(qc); h_sk_Close(qa); h_sk_Close(ql);
        }
        // what a game passes
        sk_pollfd one = {ea, SK_POLLIN, 0}; char nb[4] = {0}; t_iovec nv[2] = {{NULL, 0}, {nb, 4}}, bad = {NULL, 4}; t_msghdr nm = {NULL, 0, nv, 2, NULL, 0, 0}, bm = {NULL, 0, &bad, 1, NULL, 0, 0};
        CHECK(FAILS(dm_sk_poll(&one, (uint64_t)1 << 40, 0), SK_EINVAL, LIBC_EINVAL) && FAILS(dm_sk_poll(&one, 65537, 0), SK_EINVAL, LIBC_EINVAL), "a poll of more descriptors than there can be: EINVAL, from every Poll");
        h_sk_EventFdWrite(ea, 5);
        CHECK(FAILS(h_sk_EventFdRead(ea, NULL), 14, 14) && h_sk_EventFdRead(ea, &ev) == 0 && ev == 5, "an eventfd read with nowhere to put the count: EFAULT, and the count stays");
        sc = t_pair(sl, &sn, &sa); h_sk_Write(sc, "abcd", 4);
        CHECK(FAILS(h_sk_Read(sa, NULL, 1), 14, 14) && FAILS(h_sk_Write(sc, NULL, 1), 14, 14) && FAILS(plain_h_c_sk_RecvMsg(sa, &bm, 0), 14, 14) && FAILS(plain_h_c_sk_SendMsg(sc, &bm, 0), 14, 14),
              "a read, a write, a RecvMsg and a SendMsg with no buffer for their bytes: EFAULT");
        CHECK(plain_h_c_sk_RecvMsg(sa, &nm, 0) == 4 && !memcmp(nb, "abcd", 4), "and nothing was taken: a RecvMsg whose first vector is empty gets the four bytes in its second");
        CHECK(h_sk_Close(INT32_MIN) == -1 && h_sk_Fcntl(INT32_MIN, SK_F_GETFL, 0) == -1 && h_sk_EventFdRead(INT32_MIN, &ev) == -1 && h_sk_Read(INT32_MIN + 5, nb, 1) == -1, "the most negative descriptors are no descriptor (and no arithmetic is done on them)");
        h_sk_Close(sc); h_sk_Close(sa); h_sk_Close(ea);
        h_sk_Close(sl);
    }
    {
        char z = 0; sk_addr_in zn; int za, zl = t_listener(&zn), zc = t_pair(zl, &zn, &za);
        CHECK(h_sk_Send(zc, NULL, 0, 0) == 0 && h_sk_Recv(za, NULL, 0, 0) == 0 && FAILS(h_sk_Send(zc, &z, (uint64_t)1 << 63, 0), SK_EINVAL, LIBC_EINVAL), "a send and a recv of nothing: 0; a send longer than its result can say: EINVAL");
        h_sk_Shutdown21(za, 0);
        CHECK(FAILS(h_sk_Send(zc, &z, ~(uint64_t)1, 0), SK_EINVAL, LIBC_EINVAL), "also to an end that reads no more (it returned the length as a negative number)");
        h_sk_Close(zc); h_sk_Close(za); h_sk_Close(zl);
    }
    sk_pollfd np[2] = {{c2, SK_POLLIN, 0}, {e3, SK_POLLIN, -1}};
    CHECK(dm_sk_poll(np, 2, 0) == 1 && np[0].revents == SK_POLLNVAL && np[1].revents == 0, "a poll of a loopback socket's number that is not open: POLLNVAL (an eventfd's: no event, as any descriptor the host never made)");
    CHECK(FAILS(dm_sk_select(1024, only(c2), NULL, NULL, tv0), SK_EBADF, LIBC_EBADF) && bit(g_set, c2), "a select with it: EBADF");
    sk_pollfd mx = {c2, SK_POLLIN, 0};
    CHECK(t_onl_poll(&mx, 0) == 1 && mx.revents == SK_POLLNVAL && (mx.revents = 0, t_coop_poll(&mx, 0)) == 1 && mx.revents == SK_POLLNVAL, "so in the polls that have a co-op or an in-host services' socket beside it");

    // a loopback socket's number that is not open is the loopback's to refuse: EBADF, not the offline answer
    sk_addr_in far = {16, 2, 0x5000, 0x08080808u, {0}}; int opt = 0; unsigned ol = sizeof opt;
    CHECK(BADF(h_sk_Close(c2)) && BADF(h_nsk_Recv(c2, buf, 1, 0)) && BADF(h_nsk_Send(c2, "x", 1, 0)) && BADF(h_sk_Read(c2, buf, 1)) && BADF(h_sk_Write(c2, "x", 1)) && BADF(h_sk_RecvFrom(c2, buf, 1, 0, NULL, NULL)),
          "a closed socket's number: Close, Recv, Send, Read, Write are EBADF in both numberings");
    CHECK(BADF(h_nsk_GetSockName(c2, &pn, &pl)) && BADF(h_nsk_GetPeerName(c2, &pn, &pl)) && BADF(h_sk_GetPeerName21(c2, &pn, &pl)) && BADF(h_nsk_Fcntl(c2, SK_F_GETFL, 0)) && BADF(h_sk_Shutdown21(c2, 1))
          && BADF(h_sk_Accept(c2, NULL, NULL)) && BADF(h_sk_Listen(c2, 1)) && BADF(h_nsk_GetSockOpt(c2, 0xffff, 0x1008, &opt, &ol)) && BADF(h_nsk_SetSockOpt(c2, 0xffff, 4, &opt, 4)),
          "GetSockName, GetPeerName, Fcntl, Shutdown, Accept, Listen, GetSockOpt, SetSockOpt too");
    CHECK(BADF(h_nsk_Connect(c2, &name, 16)) && BADF(h_nsk_Bind(c2, &t_lo, 16)) && BADF(h_nsk_Connect(c2, &far, 16)) && BADF(h_nsk_Bind(c2, NULL, 0)), "Connect and Bind: the descriptor is looked at before the address");
    CHECK(BADF(h_libc_Close(c2)) && BADF(h_libc_Read(c2, buf, 1)) && BADF(h_libc_Write(c2, "x", 1)) && BADF(h_libc_Fcntl(c2, SK_F_GETFL, 0)), "and the C library's close, read, write and fcntl");
    CHECK(BADF(plain_h_sk_Recv2(c2, buf, 1, 0)) && BADF(plain_h_sk_Send2(c2, "x", 1, 0)) && BADF(plain_h_sk_Fcntl2(c2, SK_F_GETFL, 0)) && BADF(plain_h_sk_Shutdown(c2, 1)) && BADF(plain_h_c_sk_Accept(c2, NULL, NULL))
          && BADF(plain_h_c_sk_Listen(c2, 1)) && BADF(plain_h_c_sk_Shutdown(c2, 1)) && BADF(plain_h_sk_GetSockOpt2(c2, 0xffff, 0x1008, &opt, &ol)) && BADF(plain_h_sk_SetSockOpt2(c2, 0xffff, 4, &opt, 4)),
          "and the plain overloads (hle_offline.c)");

    // a connection is no descriptor until Accept hands it out
    int qc = h_nsk_Socket(2, 1, 0), q = -1;
    h_nsk_Connect(qc, &name, 16); h_sk_Write(qc, "q", 1);
    for (int i = 0; i < LO_MAX; i++) if (g_lo[i].from) q = LO_BASE + i;
    sk_pollfd qp = {q, SK_POLLIN | SK_POLLOUT, 0};
    CHECK(q >= 576 && BADF(h_nsk_Send(q, "g", 1, 0)) && BADF(h_nsk_Recv(q, buf, 1, 0)) && BADF(h_sk_Close(q)) && BADF(h_libc_Close(q)) && dm_sk_poll(&qp, 1, 0) == 1 && qp.revents == SK_POLLNVAL,
          "the number of a connection that waits for its accept: EBADF and POLLNVAL, a game that guesses it cannot send on it or close it");
    int qa = h_sk_Accept(l, NULL, NULL);
    CHECK(qa == q && h_nsk_Recv(qa, buf, 8, SK_MSG_DONTWAIT) == 1 && buf[0] == 'q' && h_sk_Write(qa, "r", 1) == 1 && h_sk_Read(qc, buf, 8) == 1 && buf[0] == 'r', "Accept hands that number out, with what was written to it meanwhile");
    // O_NONBLOCK of an accepted socket: the listener's at the accept, as FreeBSD's
    int c5 = h_nsk_Socket(2, 1, 0), c6 = h_nsk_Socket(2, 1, 0);
    h_nsk_Connect(c5, &name, 16); h_nsk_Fcntl(l, SK_F_SETFL, SK_O_NONBLOCK);
    int a5 = h_sk_Accept(l, NULL, NULL);
    h_nsk_Connect(c6, &name, 16); h_nsk_Fcntl(l, SK_F_SETFL, 0);
    int a6 = h_sk_Accept(l, NULL, NULL);
    CHECK(h_nsk_Fcntl(qa, SK_F_GETFL, 0) == 0 && h_nsk_Fcntl(a5, SK_F_GETFL, 0) == SK_O_NONBLOCK && h_nsk_Fcntl(a6, SK_F_GETFL, 0) == 0, "an accepted socket has the listener's O_NONBLOCK as it is at the accept, not as it was at the connect");
    close_all();

    // Socket's type: exactly SOCK_STREAM, with or without the flags of either numbering
    int t1 = h_nsk_Socket(2, 1 | 0x800, 0), t2 = h_nsk_Socket(2, 1 | 0x10000000 | 0x80000, 0), t3 = h_nsk_Socket(2, 1 | 0x20000000 | 0x10000000, 6);
    CHECK(t1 >= 576 && h_nsk_Fcntl(t1, SK_F_GETFL, 0) == 0x800 && t2 >= 576 && h_nsk_Fcntl(t2, SK_F_GETFL, 0) == 0 && t3 >= 576 && h_nsk_Fcntl(t3, SK_F_GETFL, 0) == SK_O_NONBLOCK,
          "SOCK_NONBLOCK in the type, the C library's 0x800 as FreeBSD's: a nonblocking socket and F_GETFL says so; SOCK_CLOEXEC alone: a blocking one");
    close_all();
    CHECK(FAILS(h_nsk_Socket(2, 0x11, 0), SK_ENETDOWN, 100) && FAILS(h_nsk_Socket(2, 5, 0), SK_ENETDOWN, 100) && FAILS(h_nsk_Socket(2, 3, 6), SK_ENETDOWN, 100) && FAILS(h_nsk_Socket(2, 1 | 0x40000000, 0), SK_ENETDOWN, 100)
          && FAILS(h_nsk_Socket(2, 0x800, 0), SK_ENETDOWN, 100) && !lo_open(576), "a type that is not SOCK_STREAM under those flags (0x11, SOCK_SEQPACKET, SOCK_RAW, an unknown flag, no type): no socket, ENETDOWN");

    // addresses: BSD's errors for what is no IPv4 address, the offline answer for every host but 127.0.0.1
    l = t_listener(&name);
    int s = h_nsk_Socket(2, 1, 0);
    sk_addr_in lo2 = {16, 2, name.port, 0x0200007fu, {0}}, lo2b = {16, 2, 0, 0x0200007fu, {0}}, v6 = {16, 28, name.port, 0x0100007fu, {0}};
    CHECK(FAILS(h_nsk_Connect(s, &lo2, 16), SK_ENETDOWN, 100) && FAILS(h_nsk_Bind(s, &lo2b, 16), SK_ENETDOWN, 100), "127.0.0.2 is another host: connect (to a port that listens on 127.0.0.1) and bind are ENETDOWN");
    CHECK(FAILS(h_nsk_Bind(s, NULL, 16), 14, 14) && FAILS(h_nsk_Connect(s, NULL, 16), 14, 14) && FAILS(h_nsk_Bind(s, &t_lo, 8), SK_EINVAL, LIBC_EINVAL) && FAILS(h_nsk_Connect(s, &name, 15), SK_EINVAL, LIBC_EINVAL)
          && FAILS(h_nsk_Bind(s, &v6, 16), 47, 97) && FAILS(h_nsk_Connect(s, &v6, 16), 47, 97), "no address: EFAULT; a short one: EINVAL; one of another family: EAFNOSUPPORT");
    CHECK(FAILS(h_nsk_Connect(l, &name, 16), 45, 95), "connect on a listener: EOPNOTSUPP, as FreeBSD");
    // names and options
    c = t_pair(l, &name, &a);
    struct { uint8_t at[4], guard[12]; } sn; unsigned sl = 4; uint8_t so[4] = {0xa5, 0xa5, 0xa5, 0xa5};
    memset(&sn, 0xa5, sizeof sn);
    CHECK(h_nsk_GetSockName(l, &sn, &sl) == 0 && sl == 16 && sn.at[0] == 16 && sn.at[1] == 2 && sn.guard[0] == 0xa5 && sn.guard[11] == 0xa5, "getsockname into 4 bytes writes 4, and says the address has 16");
    memset(&sn, 0xa5, sizeof sn); sl = 4;
    int c9 = h_nsk_Socket(2, 1, 0), peer_ok = h_nsk_GetPeerName(c, &sn, &sl) == 0 && sl == 16 && sn.at[1] == 2 && sn.guard[0] == 0xa5 && sn.guard[11] == 0xa5;
    memset(&sn, 0xa5, sizeof sn); sl = 4; h_nsk_Connect(c9, &name, 16);
    CHECK(peer_ok && h_sk_Accept(l, &sn, &sl) >= 576 && sl == 16 && sn.at[1] == 2 && sn.guard[0] == 0xa5 && sn.guard[11] == 0xa5, "so getpeername and accept");
    ol = 1;
    CHECK(h_nsk_GetSockOpt(c, 0xffff, 0x1008, so, &ol) == 0 && ol == 1 && so[0] == 1 && so[1] == 0xa5, "getsockopt into 1 byte gives the first byte of the int and says 1");
    int acc = -1, acc2 = -1; ol = sizeof acc;
    CHECK(h_nsk_GetSockOpt(l, 0xffff, 2, &acc, &ol) == 0 && acc == 1 && ol == 4 && h_nsk_GetSockOpt(c, 0xffff, 2, &acc2, &ol) == 0 && acc2 == 0, "SO_ACCEPTCONN: 1 on a listener, 0 on a connection");
    h_sk_Close(a); pl = sizeof pn; pn.port = 0;
    CHECK(h_nsk_GetPeerName(c, &pn, &pl) == 0 && pn.port == name.port && pn.addr == 0x0100007fu, "getpeername still answers once the other end is closed");
    // a port is in use while a socket is bound to it, not while a connection its listener accepted is open
    int c7 = t_pair(l, &name, &a), l2 = (h_sk_Close(l), h_nsk_Socket(2, 1, 0)), l3 = h_nsk_Socket(2, 1, 0), a8;
    CHECK(h_nsk_Bind(l2, &name, 16) == 0 && h_sk_Listen(l2, 1) == 0 && FAILS(h_nsk_Bind(l3, &name, 16), 48, 98), "a new listener binds to the port of a closed one whose accepted connection is still open (a server that starts again); a second one: EADDRINUSE");
    int c8 = t_pair(l2, &name, &a8);
    CHECK(h_sk_Write(c7, "7", 1) == 1 && h_sk_Write(c8, "8", 1) == 1 && h_sk_Read(a, buf, 8) == 1 && buf[0] == '7' && h_sk_Read(a8, buf, 8) == 1 && buf[0] == '8', "and both connections keep their own bytes");
    close_all();

    // readiness as FreeBSD gives it
    l = t_listener(&name); s = h_nsk_Socket(2, 1, 0);
    sk_pollfd rp[2] = {{s, SK_POLLIN | SK_POLLOUT, -1}, {l, SK_POLLIN | SK_POLLOUT, -1}};
    CHECK(dm_sk_poll(rp, 2, 0) == 0 && rp[0].revents == 0 && rp[1].revents == 0, "a socket not connected yet and a listener with nothing to accept: neither readable nor writable");
    c = t_pair(l, &name, &a);
    rp[0].fd = c; rp[1].fd = a;
    CHECK(h_sk_Shutdown21(c, 1) == 0 && dm_sk_poll(rp, 2, 0) == 2 && rp[0].revents == SK_POLLOUT && rp[1].revents == (SK_POLLIN | SK_POLLOUT), "after shutdown of the writing side: writable (a write fails at once), no hang-up; the other end readable (the end)");
    CHECK(h_sk_Shutdown21(c, 0) == 0 && dm_sk_poll(rp, 2, 0) == 2 && rp[0].revents == (SK_POLLIN | SK_POLLOUT | SK_POLLHUP) && rp[1].revents == (SK_POLLIN | SK_POLLOUT), "after both sides: POLLHUP; the other end is not hung up, what it writes is dropped");
    rp[1].events = 0;
    CHECK(h_sk_Close(c) == 0 && dm_sk_poll(rp + 1, 1, 0) == 1 && rp[1].revents == SK_POLLHUP, "the other end closed: POLLHUP, asked for or not");
    CHECK(dm_sk_select(1024, NULL, NULL, only(a), tv0) == 0 && !bit(g_set, a) && dm_sk_select(1024, only(a), NULL, NULL, tv0) == 1 && bit(g_set, a), "select: a hang-up is no exception (its bit is cleared), and is readable");
    {
        int64_t tx[2] = {0, 300000}, x0 = efd_now_ns(); int xr = dm_sk_select(1024, NULL, NULL, only(a), tx);
        CHECK(xr == 0 && !bit(g_set, a) && efd_now_ns() - x0 >= 300000000, "and a select for exceptions alone waits its timeout on a hung-up socket, it does not return at once");
    }
    close_all();

    // a wake-up for every change a blocked call waits for (without one the call still ends, at its next 100 ms look)
    l = t_listener(&name); c = t_pair(l, &name, &a);
    blocked_call bx = {.op = 'r', .fd = c};
    block_start(&bx); int k0 = casts(); h_sk_Write(a, "k", 1); int k1 = casts(); block_end(&bx);
    CHECK(k1 > k0 && bx.r == 1 && bx.got == 'k', "a write wakes a read blocked at the other end");
    h_nsk_Send(c, big, sizeof big, SK_MSG_DONTWAIT);   // full
    blocked_call by = {.op = 'w', .fd = c};
    block_start(&by); k0 = casts(); h_sk_Read(a, back, 100); k1 = casts(); block_end(&by);
    CHECK(k1 > k0 && by.r == 1, "a read wakes a write blocked on a full socket");
    blocked_call bz = {.op = 'a', .fd = l}; int cz = h_nsk_Socket(2, 1, 0);
    block_start(&bz); k0 = casts(); h_nsk_Connect(cz, &name, 16); k1 = casts(); block_end(&bz);
    CHECK(k1 > k0 && bz.r >= 576, "a connect wakes a blocked accept");
    close_all();
    l = t_listener(&name); c = t_pair(l, &name, &a);
    blocked_call br = {.op = 'r', .fd = c};
    block_start(&br); k0 = casts(); h_sk_Shutdown21(a, 1); k1 = casts(); block_end(&br);
    CHECK(k1 > k0 && br.r == 0, "shutdown of the writing side wakes a read blocked at the other end, which reads the end");
    blocked_call bc = {.op = 'r', .fd = a};
    block_start(&bc); k0 = casts(); h_sk_Close(c); k1 = casts(); block_end(&bc);
    CHECK(k1 > k0 && bc.r == 0, "so does close");
    close_all();
    int f1 = h_sk_EventFd(UINT64_MAX - 1, 0);
    blocked_call bw = {.op = 'E', .fd = f1};
    block_start(&bw); int f2 = (h_sk_Close(f1), h_sk_EventFd(9, EFD_NONBLOCK)); block_end(&bw);
    CHECK(f2 == f1 && bw.r == -1 && bw.err == SK_EBADF && h_sk_EventFdRead(f2, &v) == 0 && v == 9, "a write blocked on a full eventfd that is closed: EBADF, and nothing is added to the next one with its number");
    h_sk_Close(f2);
    // sends that do not wait, and one that is cut short
    l = t_listener(&name); c = t_pair(l, &name, &a);
    CHECK(h_nsk_Send(c, big, sizeof big, SK_MSG_DONTWAIT) == 65536 && FAILS(h_nsk_Send(c, big, 1, SK_MSG_DONTWAIT), SK_EAGAIN, LIBC_EAGAIN) && h_sk_Read(a, back, sizeof back) == 65536, "MSG_DONTWAIT on a blocking socket's send: what fits, then EAGAIN");
    blocked_call bs = {.op = 'W', .fd = c};
    block_start(&bs); h_sk_Close(c); block_end(&bs);
    memset(back, 0, sizeof back);
    CHECK(bs.r == 65536 && h_sk_Read(a, back, sizeof back) == 65536 && !memcmp(back, big, 65536) && h_sk_Read(a, back, 1) == 0, "a send blocked half way whose socket is closed returns what it had sent: that arrives, then the end");
    close_all();

    // timeouts
    l = t_listener(&name); c = t_pair(l, &name, &a);
    int64_t tneg[2] = {-1, 0}, tneg2[2] = {0, -5}, tsub[2] = {0, 999}, tlong[3][2] = {{2147484, 0}, {9223372036854776, 0}, {2147483, 999999}};
    CHECK(FAILS(dm_sk_select(1024, only(a), NULL, NULL, tneg), SK_EINVAL, LIBC_EINVAL) && bit(g_set, a) && FAILS(dm_sk_select(1024, only(a), NULL, NULL, tneg2), SK_EINVAL, LIBC_EINVAL), "select with a negative timeout: EINVAL");
    int64_t n0 = efd_now_ns();
    r = dm_sk_select(1024, only(a), NULL, NULL, tsub);
    CHECK(r == 0 && efd_now_ns() - n0 >= 999000, "select for 999 microseconds waits them, not none");
    for (int i = 0; i < 3; i++) {
        g_late_ms = 250; g_wfd = c; pthread_create(&th, NULL, later_send, NULL);
        r = dm_sk_select(1024, only(a), NULL, NULL, tlong[i]);
        pthread_join(th, NULL);
        CHECK(r == 1 && bit(g_set, a) && h_sk_Read(a, buf, 8) == 1, i == 2 ? "and for one whose sum of seconds and microseconds passes an int" : i ? "so for one of more milliseconds than 64 bits hold" : "select for 2,147,484 s (more milliseconds than an int holds) waits for its socket, not 100 ms");
    }
    sk_pollfd ip = {a, SK_POLLIN, 0}; uint64_t took;
    pthread_mutex_lock(&g_efd_mu); g_wakes = 8; pthread_mutex_unlock(&g_efd_mu);
    t0 = now_ms(); r = dm_sk_poll(&ip, 1, -1); took = now_ms() - t0;
    pthread_mutex_lock(&g_efd_mu); int wleft = g_wakes; g_wakes = 0; pthread_mutex_unlock(&g_efd_mu);
    CHECK(r == 0 && took >= 100 && wleft >= 6, "an endless poll returns 0 once 100 ms pass with no change: wake-ups for nothing, 60 ms apart, do not start that time again (two of eight are used)");
    int oe = h_sk_EventFd(0, 0); g_wfd = oe; pthread_create(&th, NULL, late_write, NULL);
    r = dm_sk_poll(&ip, 1, -1); t0 = now_ms(); pthread_join(th, NULL);
    CHECK(r == 0 && t0 + 1 >= atomic_load(&g_wrote_ms) + 100, "a change does: after a write to another eventfd the poll lasts 100 ms more (measured from the write, whenever the thread got to it)");
    h_sk_Close(oe);
    g_slow = 100;   // a 2 ms slice takes 200 ms
    t0 = now_ms(); r = t_onl_poll(&ip, 50); took = now_ms() - t0;
    CHECK(r == 0 && took >= 50 && took < 2500, "the poll with an in-host services' socket keeps its deadline when its slices take longer than they count: 50 ms end with the first, not after 25 of them (5 s)");
    t0 = now_ms(); r = t_coop_poll(&ip, 50); took = now_ms() - t0;
    CHECK(r == 0 && took >= 50 && took < 2500, "so the poll with a co-op socket");
    g_slow = 1;
    close_all();

    // hle_offline.c's overloads (plain sockaddr, the C interface): the same sockets
    int type = 0, pls = plain_h_sk_Socket3i(2, 1, 0), pcs = plain_h_sk_Socket3i(2, 1, 6), pc2 = plain_h_sk_Socket3i(2, 1, 0); pl = sizeof pn;
    CHECK(pls >= 576 && pcs >= 576 && plain_h_sk_Bind(pls, &t_lo, 16) == 0 && plain_h_c_sk_Listen(pls, 2) == 0 && plain_h_sk_GetSockName2(pls, &pn, &pl) == 0 && pn.port != 0 && plain_h_sk_Connect2(pcs, &pn, 16) == 0
          && plain_h_sk_Connect2(pc2, &pn, 16) == 0, "the plain overloads: Socket, Bind, Listen, GetSockName, Connect");
    h_nsk_Fcntl(pls, SK_F_SETFL, SK_O_NONBLOCK);   // so that an accept with no connection made fails here, and does not wait for the watchdog
    int pa = plain_h_sk_Accept2(pls, NULL, NULL), pa2 = plain_h_c_sk_Accept(pls, NULL, NULL);
    CHECK(pa >= 576 && pa2 >= 576 && pa != pa2 && plain_h_sk_Send2(pcs, "ab", 2, 0) == 2 && plain_h_sk_SendTo(pcs, "c", 1, 0, NULL, 0) == 1 && plain_h_sk_SendTo2(pcs, "d", 1, 0, NULL, 0) == 1 && plain_h_sk_Recv2(pa, buf, 2, 0) == 2
          && !memcmp(buf, "ab", 2) && plain_h_sk_RecvFrom2(pa, buf, 8, 0, NULL, NULL) == 2 && !memcmp(buf, "cd", 2), "Accept (both), Send, SendTo (both), Recv, RecvFrom");
    ol = sizeof type;
    CHECK(plain_h_sk_Fcntl2(pa, SK_F_GETFL, 0) == SK_O_NONBLOCK && plain_h_sk_Fcntl2(pa, SK_F_SETFL, 0x800) == 0 && plain_h_sk_Fcntl2(pa, SK_F_GETFL, 0) == 0x800 && plain_h_sk_Recv2(pa, buf, 1, 0) == -1 && plain_h_sk_Errno() == SK_EAGAIN
          && plain_h_sk_SetSockOpt2(pa, 6, 1, &type, 4) == 0 && plain_h_sk_GetSockOpt2(pa, 0xffff, 0x1008, &type, &ol) == 0 && type == 1, "Fcntl, GetLastErrno (the error kept: EAGAIN), SetSockOpt, GetSockOpt");
    CHECK(STALE(plain_h_c_sk_Accept(5, NULL, NULL)) && STALE(plain_h_c_sk_Listen(5, 1)) && STALE(plain_h_c_sk_RecvMsg(5, NULL, 0)) && STALE(plain_h_c_sk_SendMsg(5, NULL, 0)) && STALE(plain_h_c_sk_Shutdown(5, 1)),
          "nnsocket Accept, Listen, RecvMsg, SendMsg, Shutdown on a descriptor the host never made: GetLastErrno is ENETDOWN, not the EAGAIN of the call before");
    CHECK(STALE(plain_h_sk_Socket3i(2, 2, 0)) && STALE(plain_h_sk_Shutdown(5, 1)) && STALE(plain_h_sk_Bind(5, &t_lo, 16)) && STALE(plain_h_sk_SendTo(5, "x", 1, 0, NULL, 0)) && STALE(plain_h_sk_SendTo2(5, "x", 1, 0, NULL, 0))
          && STALE(plain_h_sk_RecvFrom2(5, buf, 1, 0, NULL, NULL)) && STALE(plain_h_sk_Connect2(5, &pn, 16)) && STALE(plain_h_sk_Accept2(5, NULL, NULL)) && STALE(plain_h_sk_GetSockName2(5, &pn, &pl))
          && STALE(plain_h_sk_GetSockOpt2(5, 0xffff, 0x1008, &type, &ol)) && STALE(plain_h_sk_SetSockOpt2(5, 6, 1, &type, 4)) && STALE(plain_h_sk_Fcntl2(5, SK_F_GETFL, 0)) && STALE(plain_h_sk_Recv2(5, buf, 1, 0))
          && STALE(plain_h_sk_Send2(5, "x", 1, 0)), "so every other plain overload");
    // SendMsg / RecvMsg: the vectors of a msghdr
    t_iovec out[3] = {{"he", 2}, {NULL, 0}, {"llo", 3}}, in[2] = {{buf, 3}, {buf + 8, 8}};
    t_msghdr sm = {NULL, 0, out, 3, NULL, 0, 0}, rm = {NULL, 7, in, 2, NULL, 9, 9};
    memset(buf, 0, sizeof buf);
    CHECK(plain_h_c_sk_SendMsg(pcs, &sm, 0) == 5 && plain_h_c_sk_RecvMsg(pa, &rm, SK_MSG_PEEK) == 5 && !memcmp(buf, "hel", 3) && !memcmp(buf + 8, "lo\0", 3), "SendMsg sends its vectors in order; RecvMsg with a peek fills its own, each byte once");
    memset(buf, 0, sizeof buf);
    CHECK(plain_h_c_sk_RecvMsg(pa, &rm, 0) == 5 && !memcmp(buf, "hel", 3) && !memcmp(buf + 8, "lo\0", 3) && rm.namelen == 0 && rm.controllen == 0 && rm.flags == 0 && plain_h_c_sk_RecvMsg(pa, &rm, 0) == -1
          && plain_h_sk_Errno() == SK_EAGAIN, "RecvMsg takes them (no address, no control data), then EAGAIN");
    CHECK(FAILS(plain_h_c_sk_SendMsg(pcs, NULL, 0), 14, 14) && FAILS(plain_h_c_sk_RecvMsg(pa, NULL, 0), 14, 14) && BADF(plain_h_c_sk_SendMsg(639, &sm, 0)) && BADF(plain_h_c_sk_RecvMsg(639, &rm, 0)), "no msghdr: EFAULT; a closed socket's number: EBADF");
    sk_pollfd pp = {pa2, SK_POLLIN, 0};
    CHECK(plain_h_sk_Shutdown(pcs, 1) == 0 && plain_h_sk_Recv2(pa, buf, 1, 0) == 0 && plain_h_c_sk_Shutdown(pc2, 1) == 0 && plain_h_sk_Poll(&pp, 1, 0) == 1 && pp.revents == SK_POLLIN
          && plain_h_sk_Select2(1024, only(pa2), NULL, NULL, tv0) == 1 && bit(g_set, pa2), "Shutdown (both): the other end reads the end; Poll and Select see it");
    close_all();

    // the C library's descriptors (a mark over the number): its own read, write, fcntl and close take the mark off, the host must leave them to it
    int ma; l = t_listener(&name); int mc = t_pair(l, &name, &ma);
    h_sk_Write(ma, "m", 1);
    CHECK(h_libc_Read(mc | MARK, buf, 8) == 1 && buf[0] == 'm' && h_libc_Write(mc | MARK, "x", 1) == 1 && h_sk_Read(ma, buf, 8) == 1 && buf[0] == 'x' && h_libc_Fcntl(mc | MARK, SK_F_SETFL, 0x800) == 0
          && h_nsk_Fcntl(mc, SK_F_GETFL, 0) == 0x800, "a marked descriptor: read, write and fcntl reach the C library's own with the mark on (fcntl's flags as they came)");
    sk_pollfd mp = {mc | MARK, SK_POLLIN, 0};
    CHECK(h_libc_Close(mc | MARK) == 0 && !lo_open(mc) && h_libc_Poll(&mp, 1, 0) == 1 && mp.revents == SK_POLLNVAL && mp.fd == (mc | MARK), "so close; a poll of it then: POLLNVAL");
    close_all();
    // poll's list
    CHECK(FAILS(h_libc_Poll(NULL, 300, 0), 14, 14) && FAILS(dm_sk_poll(NULL, 1, 0), 14, 14) && FAILS(h_libc_Poll(&mp, 1ul << 60, 0), SK_EINVAL, LIBC_EINVAL) && h_libc_Poll(NULL, 0, 0) == 0,
          "poll with no list: EFAULT (it read address 0); with more descriptors than any table holds: EINVAL; with none: the wait");
    int left = 0; for (int i = 576; i < 640; i++) left += g_lo[i - 576].state != 0;
    CHECK(left == 0, "no loopback socket is left, open or waiting for an accept");
}
