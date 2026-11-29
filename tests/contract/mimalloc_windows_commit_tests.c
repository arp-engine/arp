#include "mimalloc.h"
#include "mimalloc/internal.h"
#include "mimalloc/prim.h"

#include <stdio.h>

static const size_t alloc_size = 65536;
static const size_t alignment = 2 * 65536;
static void* const misaligned = (void*)(uintptr_t)0x10010000;
static void* const reservation = (void*)(uintptr_t)0x20010000;
static void* const aligned = (void*)(uintptr_t)0x20020000;
static bool inject, fail_commit, valid;
static unsigned allocations, commits, releases;

int __real__mi_prim_alloc(size_t, size_t, bool, bool, bool*, bool*, void**);
int __real__mi_prim_commit(void*, size_t, bool*);
int __real__mi_prim_free(void*, size_t);

int __wrap__mi_prim_alloc(size_t size,
    size_t hint,
    bool commit,
    bool large,
    bool* is_large,
    bool* is_zero,
    void** address)
{
    if (!inject)
        return __real__mi_prim_alloc(size, hint, commit, large, is_large, is_zero, address);
    ++allocations;
    valid &= !large;
    if (allocations == 1) {
        valid &= size == alloc_size && hint == alignment && commit;
        *address = misaligned;
    } else {
        valid &= allocations == 2 && size == alloc_size + alignment && hint == 1 && !commit;
        *address = reservation;
    }
    *is_large = false;
    *is_zero = false;
    return 0;
}

int __wrap__mi_prim_commit(void* address, size_t size, bool* zero)
{
    if (!inject)
        return __real__mi_prim_commit(address, size, zero);
    ++commits;
    valid &= address == aligned && size == alloc_size;
    *zero = false;
    return fail_commit ? 1455 : 0; /* ERROR_COMMITMENT_LIMIT */
}

int __wrap__mi_prim_free(void* address, size_t size)
{
    if (!inject)
        return __real__mi_prim_free(address, size);
    ++releases;
    valid &= releases == 1
        ? address == misaligned && size == alloc_size
        : releases == 2 && address == reservation && size == alloc_size + alignment;
    return 0;
}

int main(void)
{
    mi_process_init();
    for (unsigned failure = 0; failure < 2; ++failure) {
        mi_memid_t memid;
        allocations = commits = releases = 0;
        valid = inject = true;
        fail_commit = failure != 0;
        const int64_t before = _mi_stats_main.committed.current;
        void* address =
            _mi_os_alloc_aligned(alloc_size, alignment, true, false, &memid, &_mi_stats_main);
        inject = false;

        if (!valid || allocations != 2 || commits != 1
            || (fail_commit
                && (address != NULL || releases != 2 || _mi_stats_main.committed.current != before))
            || (!fail_commit
                && (address != aligned || releases != 1 || memid.mem.os.base != reservation))) {
            fputs(
                "Windows aligned allocation did not preserve commit/ownership semantics\n", stderr);
            return 1;
        }
    }
    puts("PASS Windows mimalloc aligned allocation on commit success and failure");
    return 0;
}
