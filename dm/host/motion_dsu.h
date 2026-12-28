// DSU (cemuhook) motion client, the protocol half: the pad data request, the pad data packet, the server's clock and the switches. No sockets: android/motion_dsu.c sends and
// receives. Protocol: https://v1993.github.io/cemuhook-protocol/ (version 1001, little-endian, CRC-32 over the packet with its CRC field zero).
// A pad data packet carries one sample in the DS4 frame cemuhook servers share: acceleration in G, flat at rest (0, -1, 0); rotation in degrees/s as pitch, yaw, roll.
// dsu_to_switch_frame turns it into the Switch frame as yuzu-lineage clients do; measured with a Joy-Con 2 through a DSU server, docs/reference/services.md
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

enum { DSU_PORT = 26760, DSU_SLOTS = 4, DSU_VERSION = 1001, DSU_PAD_DATA = 0x100002, DSU_CONNECTED = 2 };
enum { DSU_HEADER_SIZE = 16, DSU_REQUEST_SIZE = 28, DSU_PAD_SIZE = 100 };

// Byte offsets. Every message: the header, then the message type
enum { DSU_AT_MAGIC = 0, DSU_AT_VERSION = 4, DSU_AT_LENGTH = 6, DSU_AT_CRC = 8, DSU_AT_SENDER = 12, DSU_AT_TYPE = 16 };
// A pad data request
enum { DSU_AT_REQUEST_FLAGS = 20, DSU_AT_REQUEST_SLOT = 21 };
// A pad data packet (timestamp: µs, 64 bits; accel: x, y, z; gyro: pitch, yaw, roll; floats)
enum { DSU_AT_SLOT = 20, DSU_AT_STATE = 21, DSU_AT_TIMESTAMP = 68, DSU_AT_ACCEL = 76, DSU_AT_GYRO = 88 };
enum { DSU_REQUEST_BY_SLOT = 1 };
static const uint8_t DSU_CLIENT_MAGIC[4] = {'D', 'S', 'U', 'C'}, DSU_SERVER_MAGIC[4] = {'D', 'S', 'U', 'S'};

// A server drops a client that has not asked again within 5 s; asking every second keeps the subscription through a lost request
enum { DSU_ASK_NS = 1000000000 };
// Arrival later than this behind the server's own spacing re-anchors the server clock on the host clock (dsu_sample_ns)
enum { DSU_CLOCK_SLACK_NS = 20000000 };

typedef struct { int slot; uint64_t ts_us; float acc[3], rot[3]; } dsu_sample;
typedef struct { uint64_t base_us, base_ns, last_us; int set; } dsu_clock;

static inline uint32_t dsu_crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & -(c & 1));
    }
    return ~c;
}
static inline void dsu_put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void dsu_put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }
static inline uint32_t dsu_get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static inline uint32_t dsu_get32(const uint8_t *p) { return dsu_get16(p) | dsu_get16(p + 2) << 16; }
static inline uint64_t dsu_get64(const uint8_t *p) { return (uint64_t)dsu_get32(p) | (uint64_t)dsu_get32(p + 4) << 32; }
static inline float dsu_getf(const uint8_t *p) { uint32_t v = dsu_get32(p); float f; memcpy(&f, &v, sizeof f); return f; }

// The pad data request for one slot, DSU_REQUEST_SIZE bytes
static inline size_t dsu_request(uint8_t out[DSU_REQUEST_SIZE], uint32_t client_id, int slot) {
    memset(out, 0, DSU_REQUEST_SIZE);
    memcpy(out + DSU_AT_MAGIC, DSU_CLIENT_MAGIC, sizeof DSU_CLIENT_MAGIC);
    dsu_put16(out + DSU_AT_VERSION, DSU_VERSION);
    dsu_put16(out + DSU_AT_LENGTH, DSU_REQUEST_SIZE - DSU_HEADER_SIZE);
    dsu_put32(out + DSU_AT_SENDER, client_id);
    dsu_put32(out + DSU_AT_TYPE, DSU_PAD_DATA);
    out[DSU_AT_REQUEST_FLAGS] = DSU_REQUEST_BY_SLOT;
    out[DSU_AT_REQUEST_SLOT] = (uint8_t)slot;
    dsu_put32(out + DSU_AT_CRC, dsu_crc32(out, DSU_REQUEST_SIZE));
    return DSU_REQUEST_SIZE;
}

// A whole, intact pad data packet from a server, of a connected slot
static inline int dsu_is_pad_data(const uint8_t *packet, size_t n) {
    if (n < DSU_PAD_SIZE || memcmp(packet + DSU_AT_MAGIC, DSU_SERVER_MAGIC, sizeof DSU_SERVER_MAGIC)) return 0;
    if (dsu_get16(packet + DSU_AT_VERSION) != DSU_VERSION) return 0;
    if (DSU_HEADER_SIZE + dsu_get16(packet + DSU_AT_LENGTH) != DSU_PAD_SIZE) return 0;
    if (dsu_get32(packet + DSU_AT_TYPE) != DSU_PAD_DATA) return 0;
    uint8_t crc_zeroed[DSU_PAD_SIZE];
    memcpy(crc_zeroed, packet, sizeof crc_zeroed);
    memset(crc_zeroed + DSU_AT_CRC, 0, 4);
    if (dsu_crc32(crc_zeroed, sizeof crc_zeroed) != dsu_get32(packet + DSU_AT_CRC)) return 0;
    return packet[DSU_AT_SLOT] < DSU_SLOTS && packet[DSU_AT_STATE] == DSU_CONNECTED;
}

// To the Switch frame (motion_phone_to_switch): x right, y to the far edge, z out of the face; acceleration as gravity's direction; rotation right-handed in rad/s
static inline void dsu_to_switch_frame(const float accel[3], const float gyro[3], float acc[3], float rot[3]) {
    const float rad = (float)M_PI / 180.f;
    float pitch = gyro[0], yaw = gyro[1], roll = gyro[2];
    acc[0] = accel[0];
    acc[1] = -accel[2];
    acc[2] = accel[1];
    rot[0] = pitch * rad;
    rot[1] = roll * rad;
    rot[2] = -yaw * rad;
}

// A connected slot's sample, in the Switch frame. 0 for anything else: another message, a bad CRC, a short packet, a slot that is not connected, a value that is not finite
static inline int dsu_parse(const uint8_t *packet, size_t n, dsu_sample *out) {
    if (!dsu_is_pad_data(packet, n)) return 0;
    float accel[3], gyro[3];
    for (int i = 0; i < 3; i++) {
        accel[i] = dsu_getf(packet + DSU_AT_ACCEL + 4 * i);
        gyro[i] = dsu_getf(packet + DSU_AT_GYRO + 4 * i);
    }
    out->slot = packet[DSU_AT_SLOT];
    out->ts_us = dsu_get64(packet + DSU_AT_TIMESTAMP);
    dsu_to_switch_frame(accel, gyro, out->acc, out->rot);
    for (int i = 0; i < 3; i++) if (!isfinite(out->acc[i]) || !isfinite(out->rot[i])) return 0;
    return 1;
}

// The sample's time on the host clock (now_ns): the server's spacing, anchored on the arrival that came soonest, never in the future. A server that sends no timestamp, or the same
// one again, gets the arrival time
static inline uint64_t dsu_sample_ns(dsu_clock *c, uint64_t ts_us, uint64_t now) {
    int repeated = c->set && ts_us <= c->last_us;
    if (!ts_us || repeated) {
        c->set = 0;
        return now;
    }
    uint64_t t = c->set ? c->base_ns + (ts_us - c->base_us) * 1000 : 0;
    int ahead = t > now, late = !ahead && now - t > DSU_CLOCK_SLACK_NS;
    if (!c->set || ahead || late) {
        c->base_us = ts_us;
        c->base_ns = now;
        c->set = 1;
        t = now;
    }
    c->last_us = ts_us;
    return t;
}

// The client thread (android/motion_dsu.c): started with the phone's sensors when DM_DSU=1, stopped with them; both may be called again
void dm_dsu_motion_start(void);
void dm_dsu_motion_stop(void);

// DM_DSU_SERVER: "<IPv4 address>[:<port>]", default 127.0.0.1:26760. 0 when it is not that
static inline int dsu_server_parse(const char *s, char host[16], int *port) {
    strcpy(host, "127.0.0.1");
    *port = DSU_PORT;
    if (!s || !*s) return 1;
    const char *colon = strchr(s, ':');
    size_t n = colon ? (size_t)(colon - s) : strlen(s);
    if (!n || n > 15 || strspn(s, "0123456789.") < n) return 0;
    if (colon) {
        char *end;
        long p = strtol(colon + 1, &end, 10);
        if (*end || p < 1 || p > 65535) return 0;
        *port = (int)p;
    }
    memcpy(host, s, n);
    host[n] = 0;
    return 1;
}

// A slot's target: the player an Android input device of that name is, looked up before each batch of samples (device[0] set: it follows the device to another player and
// drives none while the device has no player), or a fixed player (0-based, -1 none). left: the slot is the left Joy-Con of that player's pair (dm_motion_set_hid_left)
enum { DSU_DEVICE_NAME = 64 };
typedef struct { int player, left; char device[DSU_DEVICE_NAME]; } dsu_target;
#define DSU_LEFT_SUFFIX ":left"

// One source per player and stream (its own, its left Joy-Con's), so two controllers never share one orientation: each slot's wanted player (-1 none) to the player it
// drives, -1 where another slot on the same stream outranks it for that player (rival: the slot that drives it, else -1). A device name outranks a player number (the name follows its controller), then the lower slot
static inline int dsu_outranks(const dsu_target t[DSU_SLOTS], int a, int b) {
    if (!t[a].device[0] != !t[b].device[0]) return t[a].device[0] != 0;
    return a < b;
}
static inline void dsu_routes_resolve(const dsu_target t[DSU_SLOTS], const int wanted[DSU_SLOTS], int driving[DSU_SLOTS], int rival[DSU_SLOTS]) {
    for (int slot = 0; slot < DSU_SLOTS; slot++) {
        rival[slot] = -1;
        for (int other = 0; other < DSU_SLOTS && wanted[slot] >= 0; other++)
            if (other != slot && wanted[other] == wanted[slot] && t[other].left == t[slot].left && dsu_outranks(t, other, slot)
                && (rival[slot] < 0 || dsu_outranks(t, other, rival[slot])))
                rival[slot] = other;
        driving[slot] = rival[slot] >= 0 ? -1 : wanted[slot];
    }
}

// One entry of DM_DSU_SLOTS, n characters: a player (1..players, 0 for none), or an input device's name (anything not all digits), either followed by ":left" for the
// left Joy-Con of that player's pair. 0 when it is neither
static inline int dsu_slot_entry_parse(const char *entry, size_t n, int players, dsu_target *t) {
    memset(t, 0, sizeof *t);
    t->player = -1;
    size_t suffix = strlen(DSU_LEFT_SUFFIX);
    if (n >= suffix && !strncmp(entry + n - suffix, DSU_LEFT_SUFFIX, suffix)) {
        t->left = 1;
        n -= suffix;
    }
    if (!n || n >= DSU_DEVICE_NAME) return 0;
    if (strspn(entry, "0123456789") < n) {
        memcpy(t->device, entry, n);
        return 1;
    }
    long player = strtol(entry, NULL, 10);
    if (player > players) return 0;
    t->player = (int)player - 1;
    return 1;
}

// DM_DSU_SLOTS: the entries from slot 0, comma separated; a slot not given drives none. Unset: slot n drives player n + 1. 0 when it is not that, t unchanged
static inline int dsu_slots_parse(const char *s, int players, dsu_target t[DSU_SLOTS]) {
    int unset = !s || !*s;
    dsu_target out[DSU_SLOTS];
    memset(out, 0, sizeof out);
    for (int slot = 0; slot < DSU_SLOTS; slot++) out[slot].player = unset && slot < players ? slot : -1;
    const char *entry = unset ? NULL : s;
    for (int slot = 0; entry; slot++) {
        const char *comma = strchr(entry, ',');
        size_t n = comma ? (size_t)(comma - entry) : strlen(entry);
        if (slot == DSU_SLOTS || !dsu_slot_entry_parse(entry, n, players, &out[slot])) return 0;
        entry = comma ? comma + 1 : NULL;
    }
    memcpy(t, out, sizeof out);
    return 1;
}
