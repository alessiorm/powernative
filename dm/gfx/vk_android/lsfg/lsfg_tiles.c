// SPDX-License-Identifier: GPL-3.0-or-later

// DM_LSFG_TILES (vka_framegen.c, vka_present.c): which parts of a generated frame the generate pass draws. The chain's small probe image (the flow input's luminance at a
// quarter of its size, lsfg_chain_probe) of one game frame is compared with the one before, tile by tile (tp x tp probe pixels); a tile that stayed the same for hold
// comparisons in a row, and all its 8 neighbours too, is still: the present takes it from the game frame itself (sharp HUD, text, a still background), the generate pass
// draws the rest. The neighbours and the hold cover the probe being a frame or two old when the mask is used and its quarter-size pixels. Pure code (a PC test builds it alone)
#include "lsfg.h"

// still[ty * tx_n + tx]: comparisons in a row tile (tx, ty) matched (up to 255). a, b: the probe now and before (pw x ph bytes); consec 0: b is not the frame before
void lsfg_tiles_note(uint8_t *still, const uint8_t *a, const uint8_t *b, int pw, int ph, int tp, int consec) {
    int txn = (pw + tp - 1) / tp, tyn = (ph + tp - 1) / tp;
    for (int ty = 0; ty < tyn; ty++)
        for (int tx = 0; tx < txn; tx++) {
            int eq = consec;
            for (int y = ty * tp; eq && y < ph && y < (ty + 1) * tp; y++)
                for (int x = tx * tp; eq && x < pw && x < (tx + 1) * tp; x++) eq = a[y * pw + x] == b[y * pw + x];
            uint8_t *s = &still[ty * txn + tx];
            *s = eq ? (uint8_t)(*s < 255 ? *s + 1 : 255) : 0;
        }
}

// The moving part as rectangles {x, y, w, h} in the chain's pixels (cw x ch), runs of moving tiles in a row, rows with the same run joined: their count (0: all still),
// -1 when no tile is still or more than cap rectangles are needed (the generate pass draws the whole frame then)
int lsfg_tiles_rects(const uint8_t *still, int pw, int ph, int tp, int hold, int cw, int ch, int (*r)[4], int cap) {
    int txn = (pw + tp - 1) / tp, tyn = (ph + tp - 1) / tp, n = 0, any_still = 0;
    for (int ty = 0; ty < tyn; ty++) {
        int y0 = ty * tp * ch / ph, y1 = (ty + 1) * tp * ch / ph; if (ty == tyn - 1 || y1 > ch) y1 = ch;
        for (int tx = 0, run = -1; tx <= txn; tx++) {
            int mov = 0;
            for (int dy = -1; tx < txn && !mov && dy <= 1; dy++)
                for (int dx = -1; !mov && dx <= 1; dx++) {
                    int nx = tx + dx, ny = ty + dy;
                    if (nx >= 0 && ny >= 0 && nx < txn && ny < tyn && still[ny * txn + nx] < hold) mov = 1;
                }
            if (tx < txn && !mov) any_still = 1;
            if (tx < txn && mov) { if (run < 0) run = tx; continue; }
            if (run < 0) continue;
            int x0 = run * tp * cw / pw, x1 = tx * tp * cw / pw; if (tx == txn || x1 > cw) x1 = cw;
            run = -1;
            int j = 0;
            while (j < n && !(r[j][0] == x0 && r[j][2] == x1 - x0 && r[j][1] + r[j][3] == y0)) j++;   // the same run in the row above: one taller rectangle
            if (j < n) { r[j][3] = y1 - r[j][1]; continue; }
            if (n == cap) return -1;
            r[n][0] = x0; r[n][1] = y0; r[n][2] = x1 - x0; r[n][3] = y1 - y0; n++;
        }
    }
    return any_still ? n : -1;
}
