// DSU (cemuhook) motion client: a DSU server's slots (an app on the phone that streams a controller's motion) as players' six-axis sensors, through dm_motion_set_hid, so a
// controller's own sensors through Android (nxhost_input_motion) still come first and the phone's are the fallback. DM_DSU=1 turns it on; DM_DSU_SERVER and DM_DSU_SLOTS
// (motion_dsu.h) say where and for whom. It runs while the phone's sensors do (nxhost_motion_start / _stop: the game on screen and not paused)
#include "../dm.h"
#include "../dm_input.h"
#include "../motion_dsu.h"
#include "input_android.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <unistd.h>

enum { DSU_SILENT_WARN_NS = 5000000000, DSU_POLL_MS = 100, DSU_RECEIVE_BATCH = 64 };

typedef struct { struct sockaddr_in to; dsu_target slot[DSU_SLOTS]; char name[24]; } dsu_config;

// The thread's state: driving is the player each slot last drove (-1 none), so a slot whose device changes player hands its motion over; rival the slot it last gave way to
typedef struct {
    const dsu_config *config;
    int fd;
    uint32_t client_id;
    dsu_clock clock[DSU_SLOTS];
    int driving[DSU_SLOTS], rival[DSU_SLOTS];
    int heard, warned;
    uint64_t started, asked;
} dsu_client;

static pthread_mutex_t g_dsu_mu = PTHREAD_MUTEX_INITIALIZER;   // start / stop
static pthread_t g_dsu_thread;
static int g_dsu_on;
static _Atomic int g_dsu_run;

static int dsu_slot_wanted(const dsu_target *t) { return t->device[0] || t->player >= 0; }
static int dsu_player_of(const dsu_target *t) { return t->device[0] ? nxhost_input_player_named(t->device) : t->player; }
static void dsu_motion_clear(const dsu_target *t, int player) {
    if (t->left) dm_motion_clear_hid_left(player);
    else dm_motion_clear_hid(player);
}

static int dsu_open(const dsu_config *config) {   // a socket connected to the server: datagrams from it only. -1 on failure
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0 && connect(fd, (const struct sockaddr *)&config->to, sizeof config->to) == 0) return fd;
    LOG("[RED] input: DSU motion: no socket to %s (errno %d)", config->name, errno);
    if (fd >= 0) close(fd);
    return -1;
}

// Every second: ask for each wanted slot again (the subscription), and say once if the server has sent nothing in 5 s
static void dsu_resubscribe(dsu_client *c, uint64_t now) {
    if (c->asked && now - c->asked < DSU_ASK_NS) return;
    c->asked = now;
    for (int slot = 0; slot < DSU_SLOTS; slot++) {
        if (!dsu_slot_wanted(&c->config->slot[slot])) continue;
        uint8_t request[DSU_REQUEST_SIZE];
        (void)send(c->fd, request, dsu_request(request, c->client_id, slot), 0);
    }
    if (!c->heard && !c->warned && now - c->started >= DSU_SILENT_WARN_NS) {
        c->warned = 1;
        LOG("[RED] input: DSU motion: no pad data from %s in 5 s: is the server running and a controller connected?", c->config->name);
    }
}

// Every slot to the player it drives now (one slot per player and stream: dsu_routes_resolve), before a batch's samples: a slot that changed player clears the one it drove
// (on the slot's stream), so that player's motion starts again from its next sample (two devices that swap players each start fresh, rather than one carrying the other's
// orientation and history), and every clear comes before any sample
static void dsu_reroute(dsu_client *c) {
    int wanted[DSU_SLOTS], driving[DSU_SLOTS], rival[DSU_SLOTS];
    for (int slot = 0; slot < DSU_SLOTS; slot++) wanted[slot] = dsu_slot_wanted(&c->config->slot[slot]) ? dsu_player_of(&c->config->slot[slot]) : -1;
    dsu_routes_resolve(c->config->slot, wanted, driving, rival);
    for (int slot = 0; slot < DSU_SLOTS; slot++) {
        const dsu_target *target = &c->config->slot[slot];
        int player = driving[slot], was = c->driving[slot];
        if (rival[slot] >= 0 && rival[slot] != c->rival[slot])
            LOG("[RED] input: DSU slot %d drives no one: slot %d drives player %d%s already (DM_DSU_SLOTS)", slot, rival[slot], wanted[slot] + 1,
                target->left ? "'s left Joy-Con" : "");
        c->rival[slot] = rival[slot];
        if (player == was) continue;
        if (was >= 0) dsu_motion_clear(target, was);
        if (player >= 0)
            LOG("input: player %d: %s from DSU slot %d (%s%s%s)", player + 1, target->left ? "left Joy-Con's six-axis sensor" : "six-axis sensor", slot, c->config->name,
                target->device[0] ? ", " : "", target->device);
        c->driving[slot] = player;
    }
}
static void dsu_route(dsu_client *c, const dsu_sample *s) {
    int player = c->driving[s->slot];
    if (player < 0) return;
    uint64_t t = dsu_sample_ns(&c->clock[s->slot], s->ts_us, now_ns());
    if (c->config->slot[s->slot].left) dm_motion_set_hid_left(player, s->acc, s->rot, t);
    else dm_motion_set_hid(player, s->acc, s->rot, t);
}

// Up to DSU_RECEIVE_BATCH waiting datagrams, until stopped: a busy server cannot hold off the subscription or a stop. ECONNREFUSED while no server listens, asked again next second
static void dsu_receive(dsu_client *c) {
    uint8_t packet[128];
    ssize_t n;
    dsu_reroute(c);
    for (int i = 0; i < DSU_RECEIVE_BATCH && atomic_load(&g_dsu_run) && (n = recv(c->fd, packet, sizeof packet, MSG_DONTWAIT)) > 0; i++) {
        dsu_sample s;
        if (!dsu_parse(packet, (size_t)n, &s)) continue;
        c->heard = 1;
        dsu_route(c, &s);
    }
}

static void *dsu_thread(void *arg) {
    dsu_config *config = arg;
    dsu_client c = {.config = config, .fd = dsu_open(config), .client_id = (uint32_t)now_ns() ^ (uint32_t)getpid(), .started = now_ns()};
    for (int slot = 0; slot < DSU_SLOTS; slot++) c.driving[slot] = c.rival[slot] = -1;
    while (c.fd >= 0 && atomic_load(&g_dsu_run)) {
        dsu_resubscribe(&c, now_ns());
        struct pollfd ready = {c.fd, POLLIN, 0};
        if (poll(&ready, 1, DSU_POLL_MS) > 0) dsu_receive(&c);
    }
    for (int slot = 0; slot < DSU_SLOTS; slot++) if (c.driving[slot] >= 0) dsu_motion_clear(&config->slot[slot], c.driving[slot]);
    if (c.fd >= 0) close(c.fd);
    free(config);
    return NULL;
}

static void dsu_server_read(dsu_config *config) {
    char host[16];
    int port;
    const char *e = getenv("DM_DSU_SERVER");
    if (!dsu_server_parse(e, host, &port) || inet_pton(AF_INET, host, &config->to.sin_addr) != 1) {
        LOG("[RED] input: DM_DSU_SERVER='%s' is not <IPv4 address>[:<port>]: using 127.0.0.1:%d", e, DSU_PORT);
        dsu_server_parse(NULL, host, &port);
        inet_pton(AF_INET, host, &config->to.sin_addr);
    }
    config->to.sin_family = AF_INET;
    config->to.sin_port = htons((uint16_t)port);
    snprintf(config->name, sizeof config->name, "%s:%d", host, port);
}
static void dsu_slots_read(dsu_config *config) {
    const char *e = getenv("DM_DSU_SLOTS");
    if (dsu_slots_parse(e, DM_PLAYERS, config->slot)) return;
    LOG("[RED] input: DM_DSU_SLOTS='%s' is not up to %d players (1..%d, 0 none) or device names separated by commas: slot n drives player n + 1", e, DSU_SLOTS, DM_PLAYERS);
    dsu_slots_parse(NULL, DM_PLAYERS, config->slot);
}
static dsu_config *dsu_config_read(void) {
    dsu_config *config = calloc(1, sizeof *config);
    if (!config) return NULL;
    dsu_server_read(config);
    dsu_slots_read(config);
    return config;
}

static void dsu_log_config(const dsu_config *config) {   // "slot 0: Joy-Con Virtual Gamepad 1, 1: player 2, 2: none, ..."
    char slots[DSU_SLOTS * (DSU_DEVICE_NAME + 32)];
    size_t used = 0;
    for (int slot = 0; slot < DSU_SLOTS; slot++) {
        const dsu_target *t = &config->slot[slot];
        char what[DSU_DEVICE_NAME + 24];
        const char *hand = t->left ? ", left Joy-Con" : "";
        if (t->device[0]) snprintf(what, sizeof what, "%s%s", t->device, hand);
        else if (t->player >= 0) snprintf(what, sizeof what, "player %d%s", t->player + 1, hand);
        else snprintf(what, sizeof what, "none");
        int w = snprintf(slots + used, sizeof slots - used, "%s%d: %s", slot ? ", " : "", slot, what);
        if (w < 0 || (size_t)w >= sizeof slots - used) break;
        used += (size_t)w;
    }
    LOG("input: DSU motion from %s: slot %s", config->name, slots);
}

static int dsu_switched_on(void) {   // DM_DSU=1, unless DM_MOTION=0 turns all live motion off
    const char *e = getenv("DM_DSU");
    if (!e || atoi(e) <= 0) return 0;
    e = getenv("DM_MOTION");
    return !e || atoi(e);
}

void dm_dsu_motion_start(void) {
    if (!dsu_switched_on()) return;
    pthread_mutex_lock(&g_dsu_mu);
    if (!g_dsu_on) {
        static int logged;
        dsu_config *config = dsu_config_read();
        if (config && !logged) {
            logged = 1;
            dsu_log_config(config);
        }
        atomic_store(&g_dsu_run, 1);
        g_dsu_on = config && pthread_create(&g_dsu_thread, NULL, dsu_thread, config) == 0;
        if (config && !g_dsu_on) free(config);
    }
    pthread_mutex_unlock(&g_dsu_mu);
}
void dm_dsu_motion_stop(void) {
    pthread_mutex_lock(&g_dsu_mu);
    if (g_dsu_on) {
        atomic_store(&g_dsu_run, 0);
        pthread_join(g_dsu_thread, NULL);
        g_dsu_on = 0;
    }
    pthread_mutex_unlock(&g_dsu_mu);
}
