// Replace untouched anonymous BSS with an unlinked file whose backing space is reserved.
#ifndef DM_MODULE_BSS_H
#define DM_MODULE_BSS_H
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

static inline int dm_module_bss_file(const char *dir, void *target, size_t size) {
    long page = sysconf(_SC_PAGESIZE);
    if (!dir || !*dir || !target || !size || page <= 0 || (uintptr_t)target % (size_t)page || size % (size_t)page) {
        errno = EINVAL;
        return 0;
    }
    char path[4096];
    int n = snprintf(path, sizeof path, "%s/nx-bss-XXXXXX", dir);
    if (n < 0 || (size_t)n >= sizeof path) {
        errno = ENAMETOOLONG;
        return 0;
    }
    int fd = mkstemp(path);
    if (fd < 0) return 0;
    void *mapping = MAP_FAILED;
    if (!unlink(path)) {
        int error = posix_fallocate(fd, 0, (off_t)size);
        if (error) errno = error;
        else mapping = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    }
    int saved = errno;
    close(fd);
    if (mapping == MAP_FAILED) {
        errno = saved;
        return 0;
    }
    // Prepare the file and mapping before touching the module's anonymous reservation.
    if (mremap(mapping, size, size, MREMAP_MAYMOVE | MREMAP_FIXED, target) == MAP_FAILED) {
        saved = errno;
        munmap(mapping, size);
        errno = saved;
        return 0;
    }
    return 1;
}
#endif
