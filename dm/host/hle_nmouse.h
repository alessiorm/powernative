// A mouse driven by the touch screen, as the Switch 2's pointer API (Nmouse) reports it, pure so tests/t_hid.c checks it with no guest: hle_hid.c feeds it the front end's
// fingers (dm_mouse_set) and answers the game's GetNmouseStates / SetNmousePointerPosition from it, under its own lock, when DM_TOUCH_MOUSE=1.
//
// How a game reads the pointer (Mewgenics, NN_Mouse::Update main+0x9e74a0, once a frame): GetNmouseStates(16) into its record; only state 0 (the newest) is looked at:
// x/y +0x10/+0x14, wheel +0x20/+0x24, buttons +0x28 (taken only when all 16 states came back), attributes +0x2c. Its pointer moves by state0.xy minus the game's own pointer
// (not minus an older state), so reporting the target position itself moves the pointer there; but the move is skipped when that difference equals the one applied last
// (main+0x9e7c5c), so a second equal step is dropped and, with a still finger, stays dropped. After the update it writes its pointer back (SetNmousePointerPosition, every
// frame). Buttons: bit 0 left, bit 1 right, bit 2 middle (main+0x9e7f50); a button event goes out at the pointer as moved in the same update.
//
// Gestures (positions in the game's pointer range, the w x h InitializeNmouse got):
//   · touch down: the pointer goes to the finger; moving it moves the pointer with no button (hover);
//   · a quick tap (lifted within NM_TAP_NS, moved less than the slop) is one left click at the tap, but only once the window (win, NM_DTAP_NS by default) has gone by with no
//     second touch near it (the click is deferred so that the tap of a tap-then-hold drag never clicks): down for one read, up for the next, each sent once the game's pointer
//     is there (written back) or after NM_WAIT_READS reads;
//   · a second touch near the tap within the window decides what the tap was: when it moves past the slop or is held longer than NM_TAP_NS it is a click-drag (the tap's click
//     is dropped; the left button goes down where the second touch went down and is held until it lifts, the pointer following the finger); when it is itself a quick tap the
//     two are a double click (two clicks, both at the first tap, so the game's double-click radius sees one spot);
//   · a touch down far from the tap, within the window, sends the tap's click at once, then points as any touch;
//   · a quick tap with two fingers (a second finger down while the first is, the first one still) is one right click where the first finger was; two fingers on the screen
//     drop a tap's deferred click.
// Only the first finger of a touch drives the pointer; the others are left out until every finger has lifted.
//
// The launcher's Mouse settings (nm_cfg; the defaults are snap, double tap, 150 ms):
//   · Mouse position "Keep last position" (keep): a touch down leaves the pointer where it is; once the finger has left the slop the pointer moves by the finger's further
//     movement, 1:1 in pointer pixels and clamped to the range (a trackpad); every click, drag press and right click is at the pointer, not at the finger. The slop, the
//     moved test and "near the tap" are measured on the finger.
//   · Drag and drop action "Tap and hold" (hold): one finger down that stays within the slop for the whole window puts the left button down at once, at the pointer, and holds
//     it until the lift (the pointer following); lifted earlier with no move = one left click at the lift, sent at once (no deferral, so a double tap is two clicks); moved
//     past the slop before the window = hover for the rest of that touch; a second finger before the window = no press (a quick two-finger tap stays a right click).
//   · Drag and drop window (win, 100..500 ms by 50): the double-tap window and the click deferral above, or the hold time and the tap limit in hold.
#pragma once
#include <stdint.h>
#include <string.h>

#define NM_TAP_NS 200000000ull      // a tap: down to up within this
#define NM_DTAP_NS 150000000ull     // the double-tap window by default (the launcher's Drag and drop window, 150 ms): a tap's click waits this long for a second touch near it; a single click's added latency
#define NM_TAP2_NS 300000000ull     // a two-finger tap: the first finger down to its lift within this
enum { NM_WAIT_READS = 4, NM_Q = 32, NM_STATES = 16, NM_STATE_SIZE = 0x30 };
enum { NM_LEFT = 1u, NM_RIGHT = 2u };

typedef struct { uint32_t id; float x, y; } nm_finger;   // the same layout as front.h's dm_touch: x / y normalized to the picture, [0,1)
typedef struct {
    int w, h;                          // the pointer range (InitializeNmouse)
    // fingers (the front end's thread)
    int down, rest;                    // the first finger is down; rest: other fingers stay ignored until all have lifted
    uint32_t pid; int32_t fx, fy, x0, y0; uint64_t t_down; int moved, fingers;   // fx/fy: the pointer it aims at; x0/y0: where the finger went down
    int32_t rx, ry, ox, oy;            // the finger now; the pointer at the touch down (a drag's press goes there)
    int keep, hold; uint64_t win;      // the Mouse settings (nm_cfg): keep the pointer's position, tap and hold to drag, the window in ns
    int drag;                          // the left button is held for a drag
    int pend; uint64_t t_tap; int32_t tx, ty, tfx, tfy;  // a tap's click, deferred: its lift, the pointer there, and the finger there
    int second;                        // the touch now down came near the deferred tap within the window: a drag or the second tap, not decided yet
    int aim; int32_t ax, ay;           // after a lift: the pointer still goes there until the game has it
    struct { uint32_t b; int32_t x, y; } q[NM_Q]; int qh, qn;   // button words to report, each at its position, one per read
    // reads (the guest's thread)
    uint32_t b;                        // the button word reported now
    int64_t seq;
    int wb_have; int32_t wbx, wby;     // the game's pointer as last written back
    int prev; int32_t px, py, pwx, pwy;   // the previous read: what was reported, and the write-back before it
    int32_t ldx, ldy;                  // the step the game applied last (its own copy is what it compares against)
    int wait, stuck;
    uint8_t ring[NM_STATES][NM_STATE_SIZE];   // the states reported, newest first
    int edges;                         // button changes reported (diagnostics)
} nm_mouse;

static inline int32_t nm_px(float v, int n) { int32_t r = (int32_t)(v * (float)n); return r < 0 ? 0 : r >= n ? n - 1 : r; }
static inline int32_t nm_abs(int32_t v) { return v < 0 ? -v : v; }
static inline int32_t nm_slop(const nm_mouse *m) { int32_t s = m->h / 40; return s < 4 ? 4 : s; }   // 27 px at 1080
static void nm_push(nm_mouse *m, uint32_t b, int32_t x, int32_t y) {
    if (m->qn == NM_Q) return;   // a burst far beyond what a person taps: the rest is dropped
    int k = (m->qh + m->qn++) % NM_Q; m->q[k].b = b; m->q[k].x = x; m->q[k].y = y;
}
static void nm_init(nm_mouse *m, int w, int h) { memset(m, 0, sizeof *m); m->w = w; m->h = h; m->win = NM_DTAP_NS; }
static void nm_click(nm_mouse *m, int32_t x, int32_t y) { nm_push(m, NM_LEFT, x, y); nm_push(m, 0, x, y); }
static void nm_drag(nm_mouse *m) { m->drag = 1; m->second = 0; m->pend = 0; nm_push(m, NM_LEFT, m->ox, m->oy); }   // a drag starts: no click, left held from the touch down's pointer
static inline int32_t nm_clamp(int32_t v, int n) { return v < 0 ? 0 : v >= n ? n - 1 : v; }
// The window in ms as the launcher gives it: 100..500 by 50 (rounded)
static inline uint64_t nm_win_ns(int ms) { ms = ms < 100 ? 100 : ms > 500 ? 500 : ms; return (uint64_t)((ms + 25) / 50 * 50) * 1000000ull; }
// Where the pointer is meant to be when no finger is down: a lift's aim, else the last queued button's position, else the game's write-back, else the centre
static void nm_cur(const nm_mouse *m, int32_t *x, int32_t *y) {
    if (m->aim) { *x = m->ax; *y = m->ay; }
    else if (m->qn) { int k = (m->qh + m->qn - 1) % NM_Q; *x = m->q[k].x; *y = m->q[k].y; }
    else if (m->wb_have) { *x = m->wbx; *y = m->wby; }
    else { *x = m->w / 2; *y = m->h / 2; }
}
// The Mouse settings (keep: Keep last position; hold: Tap and hold; win in ns). A change drops a deferred click and an undecided touch, lets a held drag go where the pointer
// is, and ends the touch in progress (its fingers are ignored until all have lifted). Returns 1 when it queued button changes
static int nm_cfg(nm_mouse *m, int keep, int hold, uint64_t win) {
    keep = !!keep; hold = !!hold;
    if (m->keep == keep && m->hold == hold && m->win == win) return 0;
    m->keep = keep; m->hold = hold; m->win = win;
    int r = 0;
    m->pend = m->second = 0;
    if (m->drag) { nm_push(m, 0, m->fx, m->fy); m->drag = 0; r = 1; }
    if (m->down) { m->down = 0; m->rest = 1; m->aim = 1; m->ax = m->fx; m->ay = m->fy; }
    return r;
}
// What time alone decides (now in ns; the front end's events and the game's reads both call it): the deferred click once the window has passed with no second touch, a
// second touch held past a tap's time (a drag), and in hold a still finger held for the window (a drag). Returns 1 when it queued button changes
static int nm_tick(nm_mouse *m, uint64_t now) {
    if (m->hold && m->down && !m->drag && !m->moved && m->fingers == 1 && now - m->t_down >= m->win) { nm_drag(m); return 1; }
    if (m->second && m->down && now - m->t_down > NM_TAP_NS) { nm_drag(m); return 1; }
    if (m->pend && !m->second && now - m->t_tap > m->win) { m->pend = 0; nm_click(m, m->tx, m->ty); return 1; }
    return 0;
}
// The mouse is going away (the launcher's Touch input left Mouse): a deferred click and an undecided touch are dropped, a held button is let go at once (not queued behind
// a position the game may never reach). Returns 1 when a button was down
static int nm_leave(nm_mouse *m) {
    m->pend = m->second = m->drag = 0; m->qn = 0; m->wait = 0; m->down = 0; m->rest = 0;
    int b = m->b != 0; m->b = 0; return b;
}
// The touch was cancelled (the system took the gesture, Android's ACTION_CANCEL: for example the display changed under the finger). It is not a lift: no click comes from it.
// A deferred click and an undecided touch are dropped, and the touch in progress ends with no button: no tap's click, no double click, no right click. A held drag is let
// go at the pointer; when its press is still waiting in the queue (not reported yet), the press is dropped, so the game sees no click. The mouse stays. Returns 1 when it
// queued or dropped a button change
static int nm_cancel(nm_mouse *m) {
    int r = 0;
    m->pend = m->second = 0;
    if (m->drag) {
        int k = (m->qh + m->qn - 1) % NM_Q;
        if (m->qn && m->q[k].b == NM_LEFT) { if (!--m->qn) m->wait = 0; }   // the press is the last button queued (nm_drag) and not reported: dropped
        else nm_push(m, 0, m->fx, m->fy);                                     // it went out: the release
        m->drag = 0; r = 1;
    }
    if (m->down) { m->aim = 1; m->ax = m->fx; m->ay = m->fy; }
    m->down = 0; m->rest = 0;
    return r;
}
// The whole set of fingers, as the front end pushes it on each change (n = 0: all lifted); now in ns. Returns 1 when a gesture produced button changes
static int nm_feed(nm_mouse *m, const nm_finger *f, int n, uint64_t now) {
    if (m->w <= 0 || m->h <= 0) return 0;
    int r = nm_tick(m, now);
    if (!m->down) {
        if (n <= 0) { m->rest = 0; return r; }
        if (m->rest) return r;
        m->down = 1; m->pid = f[0].id; m->rx = m->x0 = nm_px(f[0].x, m->w); m->ry = m->y0 = nm_px(f[0].y, m->h);
        if (m->keep) nm_cur(m, &m->fx, &m->fy); else { m->fx = m->rx; m->fy = m->ry; }   // keep: the pointer stays; snap: it goes to the finger
        m->ox = m->fx; m->oy = m->fy;
        m->t_down = now; m->moved = 0; m->fingers = n; m->aim = 0; m->second = 0;
        if (m->pend) {
            int32_t near = nm_slop(m) * 3;
            if (n >= 2) m->pend = 0;                                                                     // two fingers: no click from the tap
            else if (nm_abs(m->rx - m->tfx) <= near && nm_abs(m->ry - m->tfy) <= near) m->second = 1;    // near (the finger): this touch decides
            else { m->pend = 0; nm_click(m, m->tx, m->ty); r = 1; }                                       // far: the tap's click now, then this touch points
        }
        return r;
    }
    int k = -1; for (int i = 0; i < n; i++) if (f[i].id == m->pid) k = i;
    if (n > m->fingers) m->fingers = n;
    if (m->fingers >= 2 && (m->pend || m->second)) m->pend = m->second = 0;   // a second finger: the tap's click is dropped (a two-finger tap is a right click)
    if (k >= 0) {
        int32_t nx = nm_px(f[k].x, m->w), ny = nm_px(f[k].y, m->h), was = m->moved;
        if (nm_abs(nx - m->x0) > nm_slop(m) || nm_abs(ny - m->y0) > nm_slop(m)) m->moved = 1;
        if (!m->keep) { m->fx = nx; m->fy = ny; }
        else if (was) { m->fx = nm_clamp(m->fx + nx - m->rx, m->w); m->fy = nm_clamp(m->fy + ny - m->ry, m->h); }   // keep: the moves after the slop, from where it was left
        m->rx = nx; m->ry = ny;
        if (m->second && m->moved) { nm_drag(m); r = 1; }
        return r;
    }
    // the first finger has lifted
    if (m->second) {   // the touch after a tap, not decided while it was down
        if (!m->moved && now - m->t_down <= NM_TAP_NS) { nm_click(m, m->tx, m->ty); nm_click(m, m->tx, m->ty); m->pend = m->second = 0; }   // a double tap: two clicks
        else { nm_drag(m); nm_push(m, 0, m->fx, m->fy); m->drag = 0; }   // a drag no event showed in time (no read between): pressed and released
        r = 1;
    }
    else if (m->drag) { nm_push(m, 0, m->fx, m->fy); m->drag = 0; r = 1; }
    else if (m->hold && !m->moved && m->fingers == 1 && now - m->t_down < m->win) { nm_click(m, m->fx, m->fy); r = 1; }   // hold: lifted before the window = a click now
    else if (!m->hold && !m->moved && m->fingers == 1 && now - m->t_down <= NM_TAP_NS) { m->pend = 1; m->t_tap = now; m->tx = m->fx; m->ty = m->fy; m->tfx = m->rx; m->tfy = m->ry; }   // a tap: its click waits for the window
    // A tap with two fingers (the first one still, both on within NM_TAP2_NS) is one right click where the first finger was
    else if (!m->moved && m->fingers >= 2 && now - m->t_down <= NM_TAP2_NS) { nm_push(m, NM_RIGHT, m->fx, m->fy); nm_push(m, 0, m->fx, m->fy); r = 1; }
    m->down = 0; m->rest = n > 0; m->aim = 1; m->ax = m->fx; m->ay = m->fy;
    return r;
}
// The game wrote its pointer back (SetNmousePointerPosition)
static void nm_writeback(nm_mouse *m, int32_t x, int32_t y) { m->wb_have = 1; m->wbx = x; m->wby = y; }
// One GetNmouseStates read at now (ns): fills min(n, 16) states of 0x30 bytes, newest first, and returns that count
static int nm_read(nm_mouse *m, void *out, int n, uint64_t now) {
    if (n <= 0) return 0;
    nm_tick(m, now);
    if (n > NM_STATES) n = NM_STATES;
    int32_t cx = m->wb_have ? m->wbx : m->w / 2, cy = m->wb_have ? m->wby : m->h / 2;   // the game starts its pointer at the centre (main+0x9e7334)
    // What the game did with the previous read: a write-back that moved is the step it applied; one that did not means it applied a zero step (or skipped an equal one)
    if (m->prev && m->wb_have) {
        if (cx != m->pwx || cy != m->pwy) { m->ldx = cx - m->pwx; m->ldy = cy - m->pwy; }
        else if (m->px - m->pwx != m->ldx || m->py - m->pwy != m->ldy) { m->ldx = m->px - m->pwx; m->ldy = m->py - m->pwy; }
    }
    // Where the pointer should be, and the button word: a queued button waits at its own position until the game's pointer is there
    int32_t tx = cx, ty = cy; int pop = 0;
    if (m->qn) {
        tx = m->q[m->qh].x; ty = m->q[m->qh].y;
        if ((cx == tx && cy == ty) || ++m->wait > NM_WAIT_READS) pop = 1;
    } else if (m->down) { tx = m->fx; ty = m->fy; }
    else if (m->aim) { tx = m->ax; ty = m->ay; if (cx == tx && cy == ty) m->aim = 0; }
    if (pop) { if (m->b != m->q[m->qh].b) m->edges++; m->b = m->q[m->qh].b; m->qh = (m->qh + 1) % NM_Q; m->qn--; m->wait = 0; }
    int32_t sx = tx, sy = ty;
    if (m->wb_have) {
        int32_t dx = tx - cx, dy = ty - cy;
        // The same non-zero step as the last applied one would be dropped: step one pixel further (the next read comes back that pixel)
        if ((dx || dy) && dx == m->ldx && dy == m->ldy) sx += dx >= 0 ? 1 : -1;
        // Still not there although the same position went out twice with no move in between (a step the model above did not see): a zero step resets the game's last step
        else if ((dx || dy) && m->prev && m->px == tx && m->py == ty && m->pwx == cx && m->pwy == cy) { if (++m->stuck >= 2) { sx = cx; sy = cy; m->stuck = 0; } }
        else m->stuck = 0;
    }
    m->prev = 1; m->px = sx; m->py = sy; m->pwx = cx; m->pwy = cy;
    // the new state, then the older ones
    memmove(m->ring[1], m->ring[0], (NM_STATES - 1) * NM_STATE_SIZE);
    uint8_t *s = m->ring[0]; memset(s, 0, NM_STATE_SIZE);
    int first = !m->seq; int64_t seq = first ? (m->seq = NM_STATES) : ++m->seq; uint32_t attr = 2;   // attribute bit 1: connected (main+0x9e7a50)
    memcpy(s + 0x00, &seq, 8); memcpy(s + 0x10, &sx, 4); memcpy(s + 0x14, &sy, 4); memcpy(s + 0x28, &m->b, 4); memcpy(s + 0x2c, &attr, 4);
    for (int i = 1; first && i < NM_STATES; i++) { int64_t o = seq - i; memcpy(m->ring[i], s, NM_STATE_SIZE); memcpy(m->ring[i], &o, 8); }   // the first read: the same state before it, older samples
    memcpy(out, m->ring, (size_t)n * NM_STATE_SIZE);
    return n;
}
