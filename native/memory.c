#include "platform.h"

/* Freestanding x64 compiler runtime for structure copies and zero fills. */
void *memcpy(void *destination, const void *source, size_t count) {
    void *result = destination;
    __asm__ volatile("rep movsb" : "+D"(destination), "+S"(source), "+c"(count) : : "memory");
    return result;
}

void *memset(void *destination, int byte, size_t count) {
    void *result = destination;
    __asm__ volatile("rep stosb" : "+D"(destination), "+c"(count) : "a"((unsigned char)byte) : "memory");
    return result;
}

/* Physical page allocator built from the UEFI memory map. Allocated pages
   are zeroed; freed pages merge back into the sorted free range list. */
enum { PMM_PAGE = 4096, PMM_RANGES = 128 };
struct pmm_range { uint64_t start, pages; };
static struct pmm_range ranges[PMM_RANGES];
static unsigned range_count;
static uint64_t total_pages, free_pages;
static uint32_t double_frees;

uint32_t pmm_double_frees(void) { return double_frees; }

void pmm_init(const struct boot_info *boot) {
    range_count = 0;
    total_pages = 0;
    free_pages = 0;
    for (size_t offset = 0; offset + boot->descriptor_bytes <= boot->map_bytes;
         offset += boot->descriptor_bytes) {
        const struct memory_range *range = (const void *)(boot->map + offset);
        if (range->type != 7 /* EfiConventionalMemory */ ||
            (range->attributes >> 63) || (range->physical % PMM_PAGE) ||
            range->pages > (UINT64_MAX - range->physical) / PMM_PAGE)
            continue;
        uint64_t start = range->physical < 0x100000 ? 0x100000 : range->physical;
        uint64_t end = range->physical + range->pages * PMM_PAGE;
        if (start >= end || range_count == PMM_RANGES) continue;
        ranges[range_count++] = (struct pmm_range){start / PMM_PAGE, (end - start) / PMM_PAGE};
    }
    for (unsigned i = 1; i < range_count; ++i) {
        struct pmm_range key = ranges[i];
        unsigned j = i;
        while (j > 0 && ranges[j-1].start > key.start) { ranges[j] = ranges[j-1]; --j; }
        ranges[j] = key;
    }
    unsigned merged = 0;
    for (unsigned i = 0; i < range_count; ++i) {
        if (merged > 0 && ranges[merged-1].start + ranges[merged-1].pages >= ranges[i].start) {
            uint64_t end = ranges[i].start + ranges[i].pages;
            uint64_t previous = ranges[merged-1].start + ranges[merged-1].pages;
            if (end > previous) ranges[merged-1].pages = end - ranges[merged-1].start;
        } else {
            ranges[merged++] = ranges[i];
        }
    }
    range_count = merged;
    for (unsigned i = 0; i < range_count; ++i) total_pages += ranges[i].pages;
    free_pages = total_pages;
}

uint64_t pmm_alloc(unsigned pages) {
    if (!pages) return 0;
    for (unsigned i = 0; i < range_count; ++i) {
        if (ranges[i].pages < pages) continue;
        uint64_t address = ranges[i].start * PMM_PAGE;
        ranges[i].start += pages;
        ranges[i].pages -= pages;
        if (!ranges[i].pages) {
            for (unsigned j = i; j + 1 < range_count; ++j) ranges[j] = ranges[j+1];
            --range_count;
        }
        free_pages -= pages;
        memset((void *)(uintptr_t)address, 0, (size_t)pages * PMM_PAGE);
        return address;
    }
    return 0;
}

void pmm_free(uint64_t address, unsigned pages) {
    if (!address || !pages || address % PMM_PAGE) return;
    uint64_t start = address / PMM_PAGE;
    for (unsigned k = 0; k < range_count; ++k)
        if (start < ranges[k].start + ranges[k].pages && start + pages > ranges[k].start) {
            ++double_frees;
            return;
        }
    memset((void *)(uintptr_t)address, 0xaa, (size_t)pages * PMM_PAGE);
    unsigned i = 0;
    while (i < range_count && ranges[i].start < start) ++i;
    if (i > 0 && ranges[i-1].start + ranges[i-1].pages == start) {
        ranges[i-1].pages += pages;
        if (i < range_count && ranges[i-1].start + ranges[i-1].pages == ranges[i].start) {
            ranges[i-1].pages += ranges[i].pages;
            for (unsigned j = i; j + 1 < range_count; ++j) ranges[j] = ranges[j+1];
            --range_count;
        }
    } else if (i < range_count && start + pages == ranges[i].start) {
        ranges[i].start = start;
        ranges[i].pages += pages;
    } else if (range_count < PMM_RANGES) {
        for (unsigned j = range_count; j > i; --j) ranges[j] = ranges[j-1];
        ranges[i] = (struct pmm_range){start, pages};
        ++range_count;
    } else {
        return;
    }
    free_pages += pages;
}

uint64_t pmm_total_pages(void) { return total_pages; }
uint64_t pmm_free_pages(void) { return free_pages; }
uint64_t pmm_used_pages(void) { return total_pages - free_pages; }
