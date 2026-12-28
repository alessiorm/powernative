// Offline service takeovers are looked up by their SDK names in the real swforce registrations. A missing or misspelled name would let the SDK call its own service client.
#include "../hle_offline.c"
#include <mach-o/getsect.h>
#include <unistd.h>

static int unexpected, checks, failed, enters, leaves;
int dm_control_read(off_t off, void *data, size_t size) { (void)off; (void)data; (void)size; return -1; }
void hle_bind_system_event(void *ev, int autoclear) { (void)ev; (void)autoclear; unexpected++; }
void dm_applet_enter(const char *name) { if (strcmp(name, "error")) unexpected++; enters++; }
void dm_applet_leave(void) { leaves++; }
// hle_offline.c's socket overloads go to the host's sockets (hle_net.c): none may run here
int dm_sk_socket(int f, int t, int p) { (void)f; (void)t; (void)p; unexpected++; return -1; }
int dm_sk_bind(int fd, const void *a, unsigned n) { (void)fd; (void)a; (void)n; unexpected++; return -1; }
int dm_sk_connect(int fd, const void *a, unsigned n) { (void)fd; (void)a; (void)n; unexpected++; return -1; }
int dm_sk_shutdown(int fd, int how) { (void)fd; (void)how; unexpected++; return -1; }
int dm_sk_name(int fd, void *a, unsigned *n, int peer) { (void)fd; (void)a; (void)n; (void)peer; unexpected++; return -1; }
int dm_sk_getopt(int fd, int l, int o, void *v, unsigned *n) { (void)fd; (void)l; (void)o; (void)v; (void)n; unexpected++; return -1; }
int dm_sk_setopt(int fd, int l, int o, const void *v, unsigned n) { (void)fd; (void)l; (void)o; (void)v; (void)n; unexpected++; return -1; }
int dm_sk_fcntl(int fd, int c, int v) { (void)fd; (void)c; (void)v; unexpected++; return -1; }
long dm_sk_recvfrom(int fd, void *d, unsigned long n, int f, void *a, unsigned *an) { (void)fd; (void)d; (void)n; (void)f; (void)a; (void)an; unexpected++; return -1; }
long dm_sk_sendto(int fd, const void *d, unsigned long n, int f, const void *a, unsigned an) { (void)fd; (void)d; (void)n; (void)f; (void)a; (void)an; unexpected++; return -1; }
int dm_sk_poll(void *fds, uint64_t n, int ms) { (void)fds; (void)n; (void)ms; unexpected++; return -1; }
uint32_t dm_ssl_builtin(void **out, uint8_t *buf, unsigned cap, const uint32_t *ids, unsigned n) { (void)out; (void)buf; (void)cap; (void)ids; (void)n; return 0; }   // hle_net.c: no certificate without the in-host services
int dm_sk_select(int n, const uint64_t *r, const uint64_t *w, const uint64_t *e, const int64_t *tv) { (void)n; (void)r; (void)w; (void)e; (void)tv; unexpected++; return -1; }
int dm_sk_errno(void) { unexpected++; return 0; }
int dm_sk_geterr(void) { unexpected++; return 0; }   // read and set only once the host keeps a socket error (a loopback socket, co-op, the in-host services): never here
void dm_sk_seterr(int e) { (void)e; unexpected++; }
// The loopback sockets of hle_net.c: none exists here, so only the questions are answered
int dm_lo_on(void) { return 0; }
int dm_lo_fd(int fd) { (void)fd; return 0; }
int dm_lo_socket(int family, int type, int protocol) { (void)family; (void)type; (void)protocol; return -2; }
int dm_lo_fcntl(int fd, int c, long v, int *out) { (void)fd; (void)c; (void)v; (void)out; return 0; }
int dm_lo_bind(int fd, const void *a, unsigned n) { (void)fd; (void)a; (void)n; unexpected++; return -1; }
int dm_lo_listen(int fd) { (void)fd; unexpected++; return -1; }
int dm_lo_connect(int fd, const void *a, unsigned n) { (void)fd; (void)a; (void)n; unexpected++; return -1; }
int dm_lo_accept(int fd, void *a, unsigned *n) { (void)fd; (void)a; (void)n; unexpected++; return -1; }
int dm_lo_name(int fd, int peer, void *a, unsigned *n) { (void)fd; (void)peer; (void)a; (void)n; unexpected++; return -1; }
int dm_lo_shutdown(int fd, int how) { (void)fd; (void)how; unexpected++; return -1; }
int dm_lo_getsockopt(int fd, int l, int o, void *v, unsigned *n) { (void)fd; (void)l; (void)o; (void)v; (void)n; unexpected++; return -1; }
int dm_lo_setsockopt(int fd) { (void)fd; unexpected++; return -1; }
long dm_lo_recv(int fd, void *d, unsigned long n, int f) { (void)fd; (void)d; (void)n; (void)f; unexpected++; return -1; }
long dm_lo_send(int fd, const void *d, unsigned long n, int f) { (void)fd; (void)d; (void)n; (void)f; unexpected++; return -1; }
long dm_lo_recvmsg(int fd, void *m, int f) { (void)fd; (void)m; (void)f; unexpected++; return -1; }
long dm_lo_sendmsg(int fd, const void *m, int f) { (void)fd; (void)m; (void)f; unexpected++; return -1; }
extern const struct mach_header_64 _mh_execute_header;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)
static void *hook(const char *name) {
    unsigned long bytes = 0;
    const hle_force_ent *entries = (const hle_force_ent *)getsectiondata(&_mh_execute_header, "__DATA", "swforce", &bytes);
    void *fn = NULL;
    unsigned count = 0;
    for (size_t i = 0; entries && i < bytes / sizeof *entries; i++) {
        if (strcmp(entries[i].name, name)) continue;
        count++; fn = entries[i].fn;
        CHECK(entries[i].why && entries[i].why[0], "takeover has a reason");
    }
    CHECK(count == 1 && fn, name);
    return count == 1 ? fn : NULL;
}
static void check_server_environment(void) {
    int (*type)(void) = hook("_ZN2nn3nsd35GetApplicationServerEnvironmentTypeEv");
    void (*identifier)(char *) = hook("_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE");
    if (type && identifier) {
        struct { char value[8]; uint8_t guard[8]; } env;
        memset(&env, 0xa5, sizeof env);
        identifier(env.value);
        CHECK(!memcmp(env.value, "lp1\0\0\0\0\0", 8), "the environment identifier is retail lp1");
        for (size_t i = 0; i < sizeof env.guard; i++) CHECK(env.guard[i] == 0xa5, "identifier writes only its eight-byte output");
        // oe::ServerEnvironmentType 1 is lp1 (the game's enum-to-name table): the type agrees with the identifier. oe::GetServerEnvironmentType reaches it through the sdk's PLT
        CHECK(type() == 1, "the server environment type is retail lp1 (1)");
    }
    Result (*status)(uint32_t *) = hook("_ZN2nn5prepo21GetTransmissionStatusEPNS0_18TransmissionStatusE");
    if (status) {
        uint32_t out = UINT32_MAX;
        CHECK(status(&out) == RES_OK, "play report status succeeds offline");
        CHECK(out == 0, "play report transmission is idle");
    }
}

static void check_friend_ids(void) {
    Result (*ids)(int *, void *, int, int, const void *) = hook("_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdEiiRKNS0_12FriendFilterE");
    Result (*ids_uid)(int *, void *, const void *, int, int, const void *) = hook("_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdERKNS2_3UidEiiRKNS0_12FriendFilterE");
    const uint64_t before[] = {0x123456789abcdef0, 0xfedcba9876543210};
    uint64_t output[2];
    uint8_t uid[16] = {1}, filter[32] = {0};
    if (ids) {
        int count = 7;
        memcpy(output, before, sizeof output);
        CHECK(ids(&count, output, 2, 2, filter) == RES_FAIL, "friend IDs without Uid remain unavailable offline");
        CHECK(count == 0, "unavailable ID list reports zero entries");
        CHECK(!memcmp(output, before, sizeof output), "unavailable ID list leaves client storage untouched");
        count = 7;
        CHECK(ids(&count, NULL, 0, 0, filter) == RES_FAIL && count == 0, "zero-capacity ID query remains empty");
    }
    if (ids_uid) {
        int count = 7;
        memcpy(output, before, sizeof output);
        CHECK(ids_uid(&count, output, uid, 2, 2, filter) == RES_FAIL, "friend IDs with Uid remain unavailable offline");
        CHECK(count == 0, "unavailable per-user ID list reports zero entries");
        CHECK(!memcmp(output, before, sizeof output), "unavailable per-user ID list leaves client storage untouched");
        count = 7;
        CHECK(ids_uid(&count, NULL, uid, 0, 0, filter) == RES_FAIL && count == 0, "zero-capacity per-user query remains empty");
    }
}

static void check_network_error(void) {
    void (*show)(Result) = hook("_ZN2nn3err23ShowNetworkServiceErrorENS_6ResultE");
    if (show) {
        FILE *log = tmpfile();
        int saved = dup(STDERR_FILENO);
        int redirected = log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0;
        CHECK(redirected, "redirect stderr for the error applet log");
        if (redirected) {
            show(0x8ad23u); // Result with module 291 and description 1110
            fflush(stderr);
            CHECK(dup2(saved, STDERR_FILENO) >= 0, "restore stderr after the error applet");
            rewind(log);
            char message[256] = {0};
            CHECK(fgets(message, sizeof message, log) && strstr(message, "module 291") && strstr(message, "description 1110"),
                  "Result error logs its module and description");
            CHECK(enters == 1 && leaves == 1, "error applet notification enters and leaves once");
        }
        if (saved >= 0) close(saved);
        if (log) fclose(log);
    }
}

int main(void) {
    check_server_environment();
    check_friend_ids();
    CHECK(enters == 0 && leaves == 0, "offline queries open no applet");
    check_network_error();
    CHECK(unexpected == 0, "offline handlers need no event binding or network operation");
    printf("offline services: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}

void *guest_sym(const char *name) { (void)name; return NULL; }   // hle_offline.c looks up the SDK's prepo AsyncContext constructor; a unit test has no guest
