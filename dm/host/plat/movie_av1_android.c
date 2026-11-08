// AV1 movies on Android: the hle_movie_av1.h interface without a decoder yet (hle_movie_av1.c is VideoToolbox + dav1d, Apple only).
// shortcut: every AV1 picture fails with one [RED] line, so a game's AV1 movies show nothing; upgrade with AMediaCodec "video/av01" or dav1d (dm/third_party/dav1d)
#include "../hle.h"
#include "../hle_movie_av1.h"

struct mav1 { int red; };

mav1 *mav1_new(void) { mav1 *a = calloc(1, sizeof *a); if (!a) die("movie: AV1 decoder allocation failed"); return a; }
void mav1_free(mav1 *a) { free(a); }
void mav1_reset(mav1 *a) { (void)a; }
int mav1_decode(mav1 *a, const uint8_t *data, size_t n, mav1_picture *out) {
    (void)data; (void)n; (void)out;
    if (!a->red++) LOG("[RED] movie: AV1 is not decoded on Android yet: the movie shows nothing");
    return -1;
}
const char *mav1_backend(const mav1 *a) { (void)a; return "none (Android)"; }
int mav1_av1c(const uint8_t *obu, size_t n, uint8_t c[4], int *w, int *h) { (void)obu; (void)n; (void)c; (void)w; (void)h; return -1; }
