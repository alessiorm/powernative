// The DSU client's protocol half (motion_dsu.h): the request, a pad data packet into the Switch frame, the server's clock on the host's, and the switches. No sockets
#include "../motion_dsu.h"
#include <stdio.h>

static int checks, fails;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)
static int near(float a, float b) { return fabsf(a - b) <= 1e-5f; }
static void putf(uint8_t *p, float f) { uint32_t v; memcpy(&v, &f, sizeof v); dsu_put32(p, v); }

// A server's pad data packet: slot, connected or not, the motion timestamp, acceleration (x, y, z) and gyro (pitch, yaw, roll)
static void pad(uint8_t r[DSU_PAD_SIZE], int slot, int state, uint64_t ts, const float acc[3], const float gyro[3]) {
    memset(r, 0, DSU_PAD_SIZE);
    memcpy(r, "DSUS", 4); dsu_put16(r + 4, DSU_VERSION); dsu_put16(r + 6, DSU_PAD_SIZE - 16); dsu_put32(r + 12, 0x11223344); dsu_put32(r + 16, DSU_PAD_DATA);
    r[20] = (uint8_t)slot; r[21] = (uint8_t)state; r[22] = 2; r[23] = 2; r[31] = state == DSU_CONNECTED;
    dsu_put32(r + 68, (uint32_t)ts); dsu_put32(r + 72, (uint32_t)(ts >> 32));
    for (int i = 0; i < 3; i++) { putf(r + 76 + 4 * i, acc[i]); putf(r + 88 + 4 * i, gyro[i]); }
    dsu_put32(r + 8, dsu_crc32(r, DSU_PAD_SIZE));
}

static void request(void) {
    uint8_t q[DSU_REQUEST_SIZE];
    CHECK(dsu_request(q, 0xA1B2C3D4, 3) == 28, "a request is 28 bytes");
    CHECK(!memcmp(q, "DSUC", 4) && q[4] == 0xE9 && q[5] == 0x03 && q[6] == 12 && q[7] == 0, "magic, version 1001, payload 12");
    CHECK(dsu_get32(q + 12) == 0xA1B2C3D4 && dsu_get32(q + 16) == DSU_PAD_DATA, "client id, then pad data");
    CHECK(q[20] == 1 && q[21] == 3, "by slot, slot 3");
    uint32_t crc = dsu_get32(q + 8); memset(q + 8, 0, 4);
    CHECK(crc == dsu_crc32(q, sizeof q), "CRC over the packet with its CRC field zero");
    CHECK(dsu_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926, "CRC-32 check value");
}

static void frame(void) {
    uint8_t r[DSU_PAD_SIZE]; dsu_sample s;
    pad(r, 1, DSU_CONNECTED, 123456789, (float[]){0, -1, 0}, (float[]){0, 0, 0});
    CHECK(dsu_parse(r, sizeof r, &s) && s.slot == 1 && s.ts_us == 123456789, "a connected slot's sample and its timestamp");
    CHECK(near(s.acc[0], 0) && near(s.acc[1], 0) && near(s.acc[2], -1), "flat at rest: gravity (0, 0, -1)");
    pad(r, 0, DSU_CONNECTED, 1, (float[]){0, 0, 1}, (float[]){0, 0, 0});
    CHECK(dsu_parse(r, sizeof r, &s) && near(s.acc[1], -1), "far edge up (z +1 on the wire, a Joy-Con 2 on its tail): gravity toward the near edge");
    pad(r, 0, DSU_CONNECTED, 1, (float[]){1, 0, 0}, (float[]){0, 0, 0});
    CHECK(dsu_parse(r, sizeof r, &s) && near(s.acc[0], 1), "right side down (x +1 on the wire): gravity to the right");
    pad(r, 0, DSU_CONNECTED, 1, (float[]){0, -1, 0}, (float[]){90, 0, 0});
    const float q = (float)M_PI / 2;
    CHECK(dsu_parse(r, sizeof r, &s) && near(s.rot[0], q) && near(s.rot[1], 0) && near(s.rot[2], 0), "far edge rising (pitch +): + about x");
    pad(r, 0, DSU_CONNECTED, 1, (float[]){0, -1, 0}, (float[]){0, 90, 0});
    CHECK(dsu_parse(r, sizeof r, &s) && near(s.rot[2], -q), "turning right (yaw +): - about z");
    pad(r, 0, DSU_CONNECTED, 1, (float[]){0, -1, 0}, (float[]){0, 0, 90});
    CHECK(dsu_parse(r, sizeof r, &s) && near(s.rot[1], q), "rolling right (roll +): + about y");
}

static void rejects(void) {
    uint8_t r[DSU_PAD_SIZE]; dsu_sample s; const float a[3] = {0, -1, 0}, g[3] = {0};
    pad(r, 0, 0, 1, a, g); CHECK(!dsu_parse(r, sizeof r, &s), "a slot that is not connected");
    pad(r, DSU_SLOTS, DSU_CONNECTED, 1, a, g); CHECK(!dsu_parse(r, sizeof r, &s), "a slot past the fourth");
    pad(r, 0, DSU_CONNECTED, 1, a, g); CHECK(!dsu_parse(r, DSU_PAD_SIZE - 1, &s), "a short packet");
    r[90] ^= 1; CHECK(!dsu_parse(r, sizeof r, &s), "a bad CRC");
    pad(r, 0, DSU_CONNECTED, 1, a, g); dsu_put32(r + 16, 0x100001); dsu_put32(r + 8, 0); dsu_put32(r + 8, dsu_crc32(r, DSU_PAD_SIZE));
    CHECK(!dsu_parse(r, sizeof r, &s), "port info, not pad data");
    pad(r, 0, DSU_CONNECTED, 1, (float[]){NAN, -1, 0}, g); CHECK(!dsu_parse(r, sizeof r, &s), "a sample that is not a number");
}

static void clock_map(void) {
    dsu_clock c = {0}; const uint64_t s = 1000000000;
    CHECK(dsu_sample_ns(&c, 5000, s) == s, "the first sample anchors on its arrival");
    CHECK(dsu_sample_ns(&c, 10000, s + 7000000) == s + 5000000, "the server's 5 ms spacing, though it arrived 2 ms late");
    CHECK(dsu_sample_ns(&c, 15000, s + 9000000) == s + 9000000, "a sample that would be in the future re-anchors on its arrival");
    CHECK(dsu_sample_ns(&c, 20000, s + 15000000) == s + 14000000, "then follows the new anchor");
    CHECK(dsu_sample_ns(&c, 25000, s + 45000000) == s + 45000000, "more than 20 ms late re-anchors");
    CHECK(dsu_sample_ns(&c, 25000, s + 50000000) == s + 50000000, "the same timestamp again: its arrival");
    CHECK(dsu_sample_ns(&c, 0, s + 55000000) == s + 55000000, "no timestamp: its arrival");
}

static void switches(void) {
    char h[16]; int port; dsu_target t[DSU_SLOTS];
    CHECK(dsu_server_parse(NULL, h, &port) && !strcmp(h, "127.0.0.1") && port == 26760, "default server");
    CHECK(dsu_server_parse("192.0.2.20:26761", h, &port) && !strcmp(h, "192.0.2.20") && port == 26761, "address and port");
    CHECK(dsu_server_parse("198.51.100.2", h, &port) && !strcmp(h, "198.51.100.2") && port == 26760, "address alone");
    CHECK(!dsu_server_parse("localhost", h, &port) && !dsu_server_parse("1.2.3.4:0", h, &port) && !dsu_server_parse("1.2.3.4:x", h, &port), "not an IPv4 address and port");
#define P(i) t[i].player
#define D(i) t[i].device
    CHECK(dsu_slots_parse(NULL, 8, t) && P(0) == 0 && P(1) == 1 && P(2) == 2 && P(3) == 3 && !D(0)[0], "default: slot n drives player n + 1");
    CHECK(dsu_slots_parse("2,0,1", 8, t) && P(0) == 1 && P(1) == -1 && P(2) == 0 && P(3) == -1, "a mapping, 0 for none, missing slots none");
    CHECK(dsu_slots_parse("Joy-Con Virtual Gamepad 1,0,0,Joy-Con Virtual Gamepad 2", 8, t) && !strcmp(D(0), "Joy-Con Virtual Gamepad 1") && P(0) == -1
          && !D(1)[0] && P(1) == -1 && !strcmp(D(3), "Joy-Con Virtual Gamepad 2"), "device names, by slot");
    CHECK(dsu_slots_parse("2nd pad", 8, t) && !strcmp(D(0), "2nd pad"), "a name that starts with a digit is a name");
    CHECK(dsu_slots_parse("Joy-Con Virtual Gamepad 1,0,0,Joy-Con Virtual Gamepad 1:left", 8, t) && !t[0].left && t[3].left && !strcmp(D(3), "Joy-Con Virtual Gamepad 1"),
          "':left': the left Joy-Con of that device's pair, the name without it");
    CHECK(dsu_slots_parse("2:left", 8, t) && P(0) == 1 && t[0].left && !D(0)[0], "':left' after a player number");
    CHECK(!dsu_slots_parse(":left", 8, t), "':left' alone is no entry");
    char longname[DSU_DEVICE_NAME + 1]; memset(longname, 'x', DSU_DEVICE_NAME); longname[DSU_DEVICE_NAME] = 0;
    CHECK(!dsu_slots_parse("9", 8, t) && !dsu_slots_parse("1,,2", 8, t) && !dsu_slots_parse("1,2,3,4,5", 8, t) && !dsu_slots_parse("1,", 8, t)
          && !dsu_slots_parse(longname, 8, t), "bad mappings: no such player, an empty slot, a fifth slot, a trailing comma, a name too long");
    dsu_slots_parse("Pad", 8, t); CHECK(!dsu_slots_parse("9", 8, t) && !strcmp(D(0), "Pad"), "a bad mapping leaves the targets as they were");
#undef P
#undef D
}

static void routes(void) {
    dsu_target t[DSU_SLOTS]; int driving[DSU_SLOTS], rival[DSU_SLOTS];
    dsu_slots_parse("1,Pad A,Pad B,2", 8, t);
    dsu_routes_resolve(t, (const int[DSU_SLOTS]){0, 1, 2, 3}, driving, rival);
    CHECK(driving[0] == 0 && driving[1] == 1 && driving[2] == 2 && driving[3] == 3 && rival[0] == -1 && rival[3] == -1, "no collision: every slot drives its own player");
    dsu_routes_resolve(t, (const int[DSU_SLOTS]){0, 0, -1, 1}, driving, rival);
    CHECK(driving[0] == -1 && rival[0] == 1 && driving[1] == 0 && rival[1] == -1, "a device name outranks a lower slot's player number");
    dsu_routes_resolve(t, (const int[DSU_SLOTS]){0, 2, 2, 1}, driving, rival);
    CHECK(driving[1] == 2 && driving[2] == -1 && rival[2] == 1 && driving[0] == 0 && driving[3] == 1, "two names on one player: the lower slot");
    dsu_routes_resolve(t, (const int[DSU_SLOTS]){1, -1, -1, 1}, driving, rival);
    CHECK(driving[0] == 1 && driving[3] == -1 && rival[3] == 0, "two numbers on one player: the lower slot");
    dsu_routes_resolve(t, (const int[DSU_SLOTS]){0, 0, 0, 0}, driving, rival);
    CHECK(driving[1] == 0 && driving[0] == -1 && driving[2] == -1 && driving[3] == -1 && rival[0] == 1 && rival[2] == 1 && rival[3] == 1,
          "four on one player: the others name the slot that drives it");
    dsu_slots_parse("Pad A,0,0,Pad A:left", 8, t);
    dsu_routes_resolve(t, (const int[DSU_SLOTS]){0, -1, -1, 0}, driving, rival);
    CHECK(driving[0] == 0 && driving[3] == 0 && rival[3] == -1, "a pair's own and left Joy-Con slots on one player: different streams, no collision");
    dsu_slots_parse("1:left,0,0,Pad A:left", 8, t);
    dsu_routes_resolve(t, (const int[DSU_SLOTS]){0, -1, -1, 0}, driving, rival);
    CHECK(driving[0] == -1 && rival[0] == 3 && driving[3] == 0, "two left Joy-Con slots on one player collide");
    dsu_routes_resolve(t, (const int[DSU_SLOTS]){-1, -1, -1, -1}, driving, rival);
    CHECK(driving[0] == -1 && rival[0] == -1 && rival[1] == -1, "slots that want no one collide with nothing");
}

int main(void) {
    request(); frame(); rejects(); clock_map(); switches(); routes();
    printf("t_motion_dsu: %d/%d passed\n", checks - fails, checks);
    return fails != 0;
}
