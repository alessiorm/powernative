// The DSU client thread (android/motion_dsu.c) against a server on a loopback socket: off without DM_DSU, the per-slot requests, a slot's samples to its player
// (DM_DSU_SLOTS), and the player's controller motion cleared on stop. dm_motion_set_hid / _clear_hid are recorded here instead of hle_hid.c's
#include "../android/motion_dsu.c"
#include <assert.h>
#include <time.h>

uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static pthread_mutex_t g_rec_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_set_player = -1, g_sets, g_cleared = -1, g_clears; static float g_acc[3]; static uint64_t g_t;
void dm_motion_set_hid(int p, const float acc[3], const float rot[3], uint64_t t) {
    (void)rot; pthread_mutex_lock(&g_rec_mu); g_set_player = p; g_sets++; memcpy(g_acc, acc, sizeof g_acc); g_t = t; pthread_mutex_unlock(&g_rec_mu);
}
void dm_motion_clear_hid(int p) { pthread_mutex_lock(&g_rec_mu); g_cleared = p; g_clears++; pthread_mutex_unlock(&g_rec_mu); }
static int g_left_player = -1, g_left_sets, g_left_cleared = -1;   // dm_motion_set_hid_left / _clear_hid_left
void dm_motion_set_hid_left(int p, const float acc[3], const float rot[3], uint64_t t) {
    (void)acc; (void)rot; (void)t; pthread_mutex_lock(&g_rec_mu); g_left_player = p; g_left_sets++; pthread_mutex_unlock(&g_rec_mu);
}
void dm_motion_clear_hid_left(int p) { pthread_mutex_lock(&g_rec_mu); g_left_cleared = p; pthread_mutex_unlock(&g_rec_mu); }
static int left_sets(void) { pthread_mutex_lock(&g_rec_mu); int s = g_left_sets; pthread_mutex_unlock(&g_rec_mu); return s; }
static int recorded(const int *v) { pthread_mutex_lock(&g_rec_mu); int x = *v; pthread_mutex_unlock(&g_rec_mu); return x; }   // a value the client thread writes
static _Atomic int g_pad_a_player = -1, g_pad_b_player = -1;   // the players input_android.c would say the devices "Pad A" and "Pad B" are
int nxhost_input_player_named(const char *name) {
    return !strcmp(name, "Pad A") ? atomic_load(&g_pad_a_player) : !strcmp(name, "Pad B") ? atomic_load(&g_pad_b_player) : -1;
}
static int sets(void) { pthread_mutex_lock(&g_rec_mu); int s = g_sets; pthread_mutex_unlock(&g_rec_mu); return s; }
static int wait_sets(int want) { for (int i = 0; i < 100 && sets() < want; i++) usleep(10000); return sets(); }

static int server(int *port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0); assert(fd >= 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(!bind(fd, (struct sockaddr *)&a, sizeof a));
    socklen_t n = sizeof a; assert(!getsockname(fd, (struct sockaddr *)&a, &n)); *port = ntohs(a.sin_port);
    return fd;
}
// The next datagram within ms, its sender in *from; 0 if none came
static ssize_t next(int fd, uint8_t *r, size_t cap, struct sockaddr_in *from, int ms) {
    struct pollfd p = {fd, POLLIN, 0}; if (poll(&p, 1, ms) <= 0) return 0;
    socklen_t n = sizeof *from; return recvfrom(fd, r, cap, 0, (struct sockaddr *)from, &n);
}
static void reply(int fd, const struct sockaddr_in *to, int slot, float ax) {
    uint8_t r[DSU_PAD_SIZE] = {0}; float acc[3] = {ax, -1, 0}; uint32_t v;
    memcpy(r, "DSUS", 4); dsu_put16(r + 4, DSU_VERSION); dsu_put16(r + 6, DSU_PAD_SIZE - 16); dsu_put32(r + 16, DSU_PAD_DATA);
    r[20] = (uint8_t)slot; r[21] = DSU_CONNECTED; dsu_put32(r + 68, 1000);
    for (int i = 0; i < 3; i++) { memcpy(&v, &acc[i], 4); dsu_put32(r + 76 + 4 * i, v); }
    dsu_put32(r + 8, dsu_crc32(r, sizeof r));
    assert(sendto(fd, r, sizeof r, 0, (const struct sockaddr *)to, sizeof *to) == (ssize_t)sizeof r);
}

int main(void) {
    int port, fd = server(&port); char addr[32]; snprintf(addr, sizeof addr, "127.0.0.1:%d", port);
    uint8_t r[128]; struct sockaddr_in from;

    unsetenv("DM_DSU"); setenv("DM_DSU_SERVER", addr, 1);
    dm_dsu_motion_start();
    assert(!next(fd, r, sizeof r, &from, 300));   // off without DM_DSU
    dm_dsu_motion_stop();

    setenv("DM_DSU", "1", 1); setenv("DM_DSU_SLOTS", "0,3", 1);   // slot 1 drives player 3 (index 2); slot 0 none
    dm_dsu_motion_start(); dm_dsu_motion_start();   // a second start is nothing
    ssize_t n = next(fd, r, sizeof r, &from, 1000);
    assert(n == DSU_REQUEST_SIZE && !memcmp(r, "DSUC", 4) && r[20] == 1 && r[21] == 1);   // asks for slot 1 only
    assert(!next(fd, r, sizeof r, &from, 200));   // and nothing else until the next second

    reply(fd, &from, 0, 0.25f);   // a slot that drives no one
    reply(fd, &from, 1, 0.5f);
    wait_sets(1);
    pthread_mutex_lock(&g_rec_mu);
    assert(g_sets == 1 && g_set_player == 2 && g_acc[0] == 0.5f && g_acc[2] == -1 && g_t && g_t <= now_ns());
    pthread_mutex_unlock(&g_rec_mu);

    n = next(fd, r, sizeof r, &from, 1500);
    assert(n == DSU_REQUEST_SIZE && r[21] == 1);   // asks again within a second and a half: the subscription stays

    dm_dsu_motion_stop(); dm_dsu_motion_stop();
    assert(g_cleared == 2);   // the player's DSU motion ends with the client

    // A slot named by its device follows that device's player
    setenv("DM_DSU_SLOTS", "Pad A", 1); g_cleared = -1; atomic_store(&g_pad_a_player, 1);
    while (next(fd, r, sizeof r, &from, 50) > 0) {}   // the first client's last requests
    dm_dsu_motion_start();
    n = next(fd, r, sizeof r, &from, 1000); assert(n == DSU_REQUEST_SIZE && r[21] == 0);   // asks for slot 0
    int base = sets();
    reply(fd, &from, 0, 0.5f); assert(wait_sets(base + 1) == base + 1 && g_set_player == 1);
    atomic_store(&g_pad_a_player, 3);   // the device moved to player 4
    reply(fd, &from, 0, 0.5f); assert(wait_sets(base + 2) == base + 2 && g_set_player == 3 && g_cleared == 1);
    atomic_store(&g_pad_a_player, -1);   // it has no player now: nothing set, player 4's DSU motion cleared
    reply(fd, &from, 0, 0.5f); usleep(200000); assert(sets() == base + 2 && g_cleared == 3);
    g_cleared = -1; dm_dsu_motion_stop(); assert(g_cleared == -1);   // nothing left to clear

    // Two devices swap players: each player is cleared once, before the other device's samples, so neither carries the other's orientation, and both keep their motion
    setenv("DM_DSU_SLOTS", "Pad A,Pad B", 1); atomic_store(&g_pad_a_player, 0); atomic_store(&g_pad_b_player, 1);
    while (next(fd, r, sizeof r, &from, 50) > 0) {}
    dm_dsu_motion_start();
    n = next(fd, r, sizeof r, &from, 1000); assert(n == DSU_REQUEST_SIZE);
    base = sets();
    reply(fd, &from, 0, 0.5f); reply(fd, &from, 1, 0.5f); assert(wait_sets(base + 2) == base + 2);
    atomic_store(&g_pad_a_player, 1); atomic_store(&g_pad_b_player, 0);
    pthread_mutex_lock(&g_rec_mu); int clears = g_clears; pthread_mutex_unlock(&g_rec_mu);
    reply(fd, &from, 0, 0.5f); reply(fd, &from, 1, 0.5f); assert(wait_sets(base + 4) == base + 4);
    pthread_mutex_lock(&g_rec_mu); assert(g_clears == clears + 2); pthread_mutex_unlock(&g_rec_mu);
    dm_dsu_motion_stop();

    // A player number and a device name on one player: only the device's slot reaches it, until the device moves away
    setenv("DM_DSU_SLOTS", "1,Pad A", 1); atomic_store(&g_pad_a_player, 0);
    while (next(fd, r, sizeof r, &from, 50) > 0) {}
    dm_dsu_motion_start();
    n = next(fd, r, sizeof r, &from, 1000); assert(n == DSU_REQUEST_SIZE);
    base = sets();
    reply(fd, &from, 0, 0.25f); reply(fd, &from, 1, 0.5f); assert(wait_sets(base + 1) == base + 1);
    usleep(200000); assert(sets() == base + 1 && g_set_player == 0 && g_acc[0] == 0.5f);
    atomic_store(&g_pad_a_player, 1);
    reply(fd, &from, 0, 0.25f); reply(fd, &from, 1, 0.5f); assert(wait_sets(base + 3) == base + 3);
    dm_dsu_motion_stop();

    // A ':left' slot feeds the left Joy-Con of the device's pair, not the player's own motion
    setenv("DM_DSU_SLOTS", "0,Pad A:left", 1); atomic_store(&g_pad_a_player, 2); g_cleared = -1;
    while (next(fd, r, sizeof r, &from, 50) > 0) {}
    dm_dsu_motion_start();
    n = next(fd, r, sizeof r, &from, 1000); assert(n == DSU_REQUEST_SIZE && r[21] == 1);   // asks for slot 1
    base = sets();
    reply(fd, &from, 1, 0.5f);
    for (int i = 0; i < 100 && !left_sets(); i++) usleep(10000);
    assert(left_sets() == 1 && recorded(&g_left_player) == 2 && sets() == base);
    dm_dsu_motion_stop();
    assert(recorded(&g_left_cleared) == 2 && recorded(&g_cleared) == -1);   // the left Joy-Con's motion ends with the client, the player's own is untouched

    // A pair's two slots: the device moving player hands both streams over and clears neither on the player they move to
    setenv("DM_DSU_SLOTS", "Pad A,0,0,Pad A:left", 1); atomic_store(&g_pad_a_player, 0); g_cleared = -1; g_left_cleared = -1;
    while (next(fd, r, sizeof r, &from, 50) > 0) {}
    dm_dsu_motion_start();
    n = next(fd, r, sizeof r, &from, 1000); assert(n == DSU_REQUEST_SIZE);
    base = sets(); int left_base = left_sets();
    reply(fd, &from, 0, 0.5f); reply(fd, &from, 3, 0.5f); assert(wait_sets(base + 1) == base + 1);
    for (int i = 0; i < 100 && left_sets() < left_base + 1; i++) usleep(10000);
    atomic_store(&g_pad_a_player, 1);
    reply(fd, &from, 0, 0.5f); assert(wait_sets(base + 2) == base + 2 && g_set_player == 1);
    for (int i = 0; i < 100 && recorded(&g_left_cleared) < 0; i++) usleep(10000);
    assert(recorded(&g_cleared) == 0 && recorded(&g_left_cleared) == 0);   // player 1 loses both streams on the first sample after the move
    dm_dsu_motion_stop();
    close(fd);
    puts("t_android_dsu: passed");
}
