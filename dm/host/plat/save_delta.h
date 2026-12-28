// Android save commit helpers. Compare actual bytes even when size and timestamps match.
#pragma once

static int xattrs_same(const char *x, const char *y) {
    char nx[1024], ny[1024]; ssize_t a = llistxattr(x, nx, sizeof nx);
    int ex = errno;
    ssize_t b = llistxattr(y, ny, sizeof ny);
    if (a < 0 && b < 0 && ex == ENOTSUP && errno == ENOTSUP) return 1;
    if (a < 0 || b < 0) return 0;
    if (a != b || memcmp(nx, ny, (size_t)a)) return 0;
    for (ssize_t o = 0; o < a; o += (ssize_t)strlen(nx + o) + 1) {
        char vx[1024], vy[1024]; ssize_t k = lgetxattr(x, nx + o, vx, sizeof vx), l = lgetxattr(y, nx + o, vy, sizeof vy);
        if (k < 0 || k != l || (k > 0 && memcmp(vx, vy, (size_t)k))) return 0;
    }
    return 1;
}
static int content_same(const char *x, const char *y) {
    enum { N = 65536 };
    int fx = open(x, O_RDONLY | O_CLOEXEC | O_NOFOLLOW), fy = open(y, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    uint8_t *bx = malloc(N), *by = malloc(N);
    int same = fx >= 0 && fy >= 0 && bx && by;
    while (same) {
        ssize_t k = read(fx, bx, N), l = read(fy, by, N);
        if (k < 0 || l < 0 || k != l || memcmp(bx, by, (size_t)k)) same = 0;
        else if (!k) break;
    }
    if (fx >= 0) close(fx);
    if (fy >= 0) close(fy);
    free(bx); free(by);
    return same;
}
static int save_same(const char *x, const struct stat *sx, const char *y, const struct stat *sy) {
    return sx->st_size == sy->st_size && (sx->st_mode & 07777) == (sy->st_mode & 07777)
        && xattrs_same(x, y) && content_same(x, y);
}

// Stage only additions and replacements. A deletion, case-only rename or type change needs
// the full two-stage journal. Never run its deletion phase against a partial snapshot.
static int stage_changed(const char *work, const char *base, const char *out) {
    name_list prev, next;
    if (names_load(base, &prev)) return -1;
    if (names_load(work, &next)) { names_free(&prev); return -1; }
    int r = 0;
    for (size_t i = 0; i < prev.n; i++) {
        if (!names_has(&next, prev.v[i])) { r = 1; break; }
    }
    for (size_t i = 0; !r && i < next.n; i++) {
        char x[4096], y[4096], z[4096];
        const char *name = next.v[i];
        if (snprintf(x, sizeof x, "%s/%s", work, name) >= (int)sizeof x ||
            snprintf(y, sizeof y, "%s/%s", base, name) >= (int)sizeof y ||
            snprintf(z, sizeof z, "%s/%s", out, name) >= (int)sizeof z) {
            errno = ENAMETOOLONG; r = -1; break;
        }
        struct stat sx, sy;
        if (lstat(x, &sx)) { r = -1; break; }
        if (!names_has(&prev, name)) {
            if (!lstat(y, &sy) || errno != ENOENT) { r = 1; break; }
            r = plat_clone_tree(x, z);
        } else if (lstat(y, &sy)) r = -1;
        else if (S_ISDIR(sx.st_mode) && S_ISDIR(sy.st_mode)) {
            if (mkdir(z, sx.st_mode & 07777)) r = -1;
            else r = stage_changed(x, y, z);
        } else if (S_ISREG(sx.st_mode) && S_ISREG(sy.st_mode)) {
            if (!save_same(x, &sx, y, &sy)) r = plat_clone_tree(x, z);
        } else r = 1;
    }
    int saved = errno;
    names_free(&prev); names_free(&next);
    errno = saved;
    return r;
}
