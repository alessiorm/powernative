// The input sizes nvnDlssNetworkBuilderGetOptimalSettings answers (hle_nvn.c): the optimal one (the output over the method's factor) and the range a game may render in.
// Without the profile's dlss_input_range (lower_div 0) the range is the optimal size alone, as before. With it the range is ceil(out / lower_div) to ceil(out / upper_div),
// widened if need be to hold the optimal size. Free of NVN, so dm/host/tests/t_nvn_dlssrange.c can check it
#ifndef NVN_DLSS_RANGE_H
#define NVN_DLSS_RANGE_H

typedef struct { int opt_w, opt_h, lo_w, lo_h, hi_w, hi_h; } nvn_dlss_sizes;   // lo: the smallest input, hi: the largest

static inline int nvn_dlss_cdiv(int v, int d) { return (v + d - 1) / d; }
// w x h: the network's output; factor: output / input of its method; lower_div >= upper_div >= 1, or lower_div 0: no range
static inline nvn_dlss_sizes nvn_dlss_sizes_of(int w, int h, int factor, int lower_div, int upper_div) {
    nvn_dlss_sizes s;
    s.opt_w = nvn_dlss_cdiv(w, factor); s.opt_h = nvn_dlss_cdiv(h, factor);
    if (lower_div <= 0 || upper_div <= 0 || upper_div > lower_div) { s.lo_w = s.hi_w = s.opt_w; s.lo_h = s.hi_h = s.opt_h; return s; }
    s.lo_w = nvn_dlss_cdiv(w, lower_div); s.lo_h = nvn_dlss_cdiv(h, lower_div);
    s.hi_w = nvn_dlss_cdiv(w, upper_div); s.hi_h = nvn_dlss_cdiv(h, upper_div);
    if (s.lo_w > s.opt_w) s.lo_w = s.opt_w;
    if (s.lo_h > s.opt_h) s.lo_h = s.opt_h;
    if (s.hi_w < s.opt_w) s.hi_w = s.opt_w;
    if (s.hi_h < s.opt_h) s.hi_h = s.opt_h;
    return s;
}
#endif
