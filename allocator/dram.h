#ifndef AEP_DRAM_H
#define AEP_DRAM_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>

#define AEP_HUGE_BYTES (2UL << 20)

// The old musl headers on some targets lack these Linux madvise constants.
#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif
#ifndef MADV_COLLAPSE
#define MADV_COLLAPSE 25
#endif

// fd may name a fresh tmpfs file of at least bytes, or -1 for anonymous
// memory. Always reserve the address range before using MAP_FIXED.
static inline void *aep_reserve_dram(size_t bytes)
{
    const size_t huge = AEP_HUGE_BYTES;
    if (!bytes || bytes % huge || bytes > SIZE_MAX - huge) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    char *base = (char *)mmap(NULL, bytes + huge, PROT_NONE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return MAP_FAILED;
    size_t lead = (-(uintptr_t)base) & (huge - 1);
    if (lead) munmap(base, lead);
    munmap(base + lead + bytes, huge - lead);
    return base + lead;
}

static inline void *aep_new_fd_dram(size_t bytes, bool shared, int fd)
{
    void *p = aep_reserve_dram(bytes);
    if (p == MAP_FAILED) return MAP_FAILED;
    int flags = MAP_FIXED | (shared ? MAP_SHARED : MAP_PRIVATE);
    if (fd < 0) flags |= MAP_ANONYMOUS;
    if (mmap(p, bytes, PROT_READ | PROT_WRITE, flags, fd, 0) == MAP_FAILED) {
        int saved = errno;
        munmap(p, bytes);
        errno = saved;
        return MAP_FAILED;
    }
    // THP policy is separate from residency. Older kernels can lack one
    // or both madvise operations. The experiment checks actual coverage.
    (void)madvise(p, bytes, MADV_HUGEPAGE);
    if (madvise(p, bytes, MADV_POPULATE_WRITE)) {
        if (errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP) {
            // This helper owns a fresh zeroed mapping only, never live DAX.
            // A writable touch is needed to avoid the shared zero page.
            volatile unsigned char *fresh = (volatile unsigned char *)p;
            for (size_t i = 0; i < bytes; i += 4096) fresh[i] = 0;
        } else {
            int saved = errno;
            munmap(p, bytes);
            errno = saved;
            return MAP_FAILED;
        }
    }
    // Some kernels populate shmem with base pages despite MADV_HUGEPAGE.
    // The benchmark verifies full PMD coverage before allowing a trial.
    if (madvise(p, bytes, MADV_COLLAPSE))
        perror("AEP: incomplete huge-page promotion");
    return p;
}

static inline void *aep_new_dram(size_t bytes, bool shared)
{
    return aep_new_fd_dram(bytes, shared, -1);
}
#endif
