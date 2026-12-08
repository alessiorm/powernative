// The DLSS input sizes GetOptimalSettings answers (dm/gfx/nvn/nvn_dlss_range.h; hle_nvn.c): without the profile's dlss_input_range, the optimal size alone (as before);
// with it, ceil(output / lower_div) to ceil(output / upper_div), holding the optimal size. Xenoblade Chronicles 3 (dlss_input_range 3 1) renders at 1024x576 into a
// 1536x864 network of the default method (input 1/2) and evaluates only inside the range
#include <stdio.h>
#include "../../gfx/nvn/nvn_dlss_range.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define SIZES(s, ow, oh, lw, lh, hw, hh) ((s).opt_w == (ow) && (s).opt_h == (oh) && (s).lo_w == (lw) && (s).lo_h == (lh) && (s).hi_w == (hw) && (s).hi_h == (hh))
#define PR(s) (s).opt_w, (s).opt_h, (s).lo_w, (s).lo_h, (s).hi_w, (s).hi_h

int main(void) {
    // no key: every size the optimal one, as the host answered before (method 0: factor 2, 1: 3, 2: 1)
    nvn_dlss_sizes s = nvn_dlss_sizes_of(1536, 864, 2, 0, 0);
    CHECK(SIZES(s, 768, 432, 768, 432, 768, 432), "no key: %d %d %d %d %d %d", PR(s));
    s = nvn_dlss_sizes_of(2560, 1441, 3, 0, 0);
    CHECK(SIZES(s, 854, 481, 854, 481, 854, 481), "no key, rounded up: %d %d %d %d %d %d", PR(s));
    // Xenoblade Chronicles 3, dlss_input_range 3 1: 512x288 to 1536x864 for the 1536x864 network; 1024x576 lies inside it, the probe's 768x432 bounds did not hold it
    s = nvn_dlss_sizes_of(1536, 864, 2, 3, 1);
    CHECK(SIZES(s, 768, 432, 512, 288, 1536, 864), "3 1 at 1536x864: %d %d %d %d %d %d", PR(s));
    CHECK(s.lo_w <= 1024 && 1024 <= s.hi_w && s.lo_h <= 576 && 576 <= s.hi_h, "1024x576 inside");
    s = nvn_dlss_sizes_of(2560, 1440, 2, 3, 1);
    CHECK(SIZES(s, 1280, 720, 854, 480, 2560, 1440), "3 1 at 2560x1440: %d %d %d %d %d %d", PR(s));
    // the range always holds the optimal size: a method whose factor is above lower_div, or below upper_div
    s = nvn_dlss_sizes_of(1920, 1080, 3, 2, 1);
    CHECK(SIZES(s, 640, 360, 640, 360, 1920, 1080), "factor 3 over lower 2: %d %d %d %d %d %d", PR(s));
    s = nvn_dlss_sizes_of(1920, 1080, 1, 4, 2);
    CHECK(SIZES(s, 1920, 1080, 480, 270, 1920, 1080), "factor 1 under upper 2: %d %d %d %d %d %d", PR(s));
    // a pair out of order or a divisor of 0 is no range
    s = nvn_dlss_sizes_of(1536, 864, 2, 1, 3);
    CHECK(SIZES(s, 768, 432, 768, 432, 768, 432), "upper over lower: %d %d %d %d %d %d", PR(s));
    s = nvn_dlss_sizes_of(1536, 864, 2, 3, 0);
    CHECK(SIZES(s, 768, 432, 768, 432, 768, 432), "upper 0: %d %d %d %d %d %d", PR(s));
    if (!fails) printf("t_nvn_dlssrange: ok\n");
    return fails != 0;
}
