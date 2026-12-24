#ifdef HALO3_64BIT
#include "../include/port_tag_address.h"
#include "../runtime/port_cpu.h"

__UINTPTR_TYPE__ port_tag_pages[PORT_TAG_PAGE_COUNT];
__UINTPTR_TYPE__ port_tag_deltas[PORT_TAG_PAGE_COUNT];
unsigned int port_tag_map_seq;
static unsigned char map_lock;

// Run before the game's static constructors. lld defines both symbols for
// the current ELF image (the NativeActivity builds as a shared object).
#if defined(__ELF__)
extern const unsigned char __ehdr_start[] __attribute__((visibility("hidden")));
extern const unsigned char _end[] __attribute__((visibility("hidden")));
__attribute__((constructor(100))) static void register_game_image(void)
{
    if (!port_tag_map(__ehdr_start, (__UINTPTR_TYPE__)_end - (__UINTPTR_TYPE__)__ehdr_start))
        __builtin_trap();
}
#elif defined(__APPLE__)
// The Mach-O image: from its header to the end of the last segment before __LINKEDIT, which holds no program data.
#include <mach-o/ldsyms.h>
#include <mach-o/loader.h>
__attribute__((constructor(100))) static void register_game_image(void)
{
    const unsigned char *image = (const unsigned char *)&_mh_execute_header;
    const struct load_command *command = (const struct load_command *)(image + sizeof(struct mach_header_64));
    __UINTPTR_TYPE__ text = 0, end = 0;
    for (unsigned int i = 0; i < _mh_execute_header.ncmds; i++) {
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment = (const struct segment_command_64 *)command;
            // __PAGEZERO, __TEXT, __DATA..., __LINKEDIT
            if (segment->segname[2] == 'T')
                text = segment->vmaddr;
            if (segment->segname[2] != 'P' && segment->segname[2] != 'L' && segment->vmaddr + segment->vmsize > end)
                end = segment->vmaddr + segment->vmsize;
        }
        command = (const struct load_command *)((const unsigned char *)command + command->cmdsize);
    }
    if (!port_tag_map(image, end - text))
        __builtin_trap();
}
#endif

static void lock_map(void)
{
    while (__atomic_test_and_set(&map_lock, __ATOMIC_ACQUIRE))
        port_cpu_relax();
}

static void unlock_map(void)
{
    __atomic_clear(&map_lock, __ATOMIC_RELEASE);
}

// Keep reverse lookups ordered by host address. Checking the actual byte count
// matters for adjacent unaligned allocations sharing a native page.
typedef struct {
    __UINTPTR_TYPE__ base;
    __SIZE_TYPE__ size;
    unsigned int guest;
} address_range;

static address_range ranges[PORT_TAG_PAGE_COUNT];
static unsigned int count;

static unsigned int lower_bound(__UINTPTR_TYPE__ address)
{
    unsigned int lo = 0, hi = count;
    while (lo < hi) {
        unsigned int mid = lo + (hi - lo) / 2;
        if (ranges[mid].base < address)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static unsigned int map_range(const void *pointer, __SIZE_TYPE__ size, unsigned int lo, unsigned int hi, unsigned int alignment)
{
    if (!pointer || !size || size > hi - lo || !alignment || (alignment & (alignment - 1)))
        return 0;
    if (alignment < PORT_TAG_PAGE_SIZE)
        alignment = PORT_TAG_PAGE_SIZE;
    __UINTPTR_TYPE__ base = (__UINTPTR_TYPE__)pointer;
    unsigned int pages = (unsigned int)((size + PORT_TAG_PAGE_SIZE - 1) >> PORT_TAG_PAGE_SHIFT);
    lock_map();
    unsigned int insert = lower_bound(base);
    if ((insert && base - ranges[insert - 1].base < ranges[insert - 1].size) ||
        (insert < count && ranges[insert].base - base < size)) {
        unlock_map();
        return 0;
    }
    unsigned int run = 0;
    for (unsigned int i = lo >> PORT_TAG_PAGE_SHIFT; i < hi >> PORT_TAG_PAGE_SHIFT; ++i) {
        unsigned int guest = i << PORT_TAG_PAGE_SHIFT;
        if (__atomic_load_n(&port_tag_pages[i], __ATOMIC_RELAXED) || (!run && (guest & (alignment - 1)))) {
            run = 0;
            continue;
        }
        if (++run == pages) {
            unsigned int first = i + 1 - pages;
            guest = first << PORT_TAG_PAGE_SHIFT;
            __atomic_fetch_add(&port_tag_map_seq, 1u, __ATOMIC_ACQ_REL);
            __atomic_thread_fence(__ATOMIC_ACQ_REL);
            for (unsigned int k = count; k > insert; --k) {
                __atomic_store_n(&ranges[k].base, ranges[k - 1u].base, __ATOMIC_RELAXED);
                __atomic_store_n(&ranges[k].size, ranges[k - 1u].size, __ATOMIC_RELAXED);
                __atomic_store_n(&ranges[k].guest, ranges[k - 1u].guest, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&ranges[insert].base, base, __ATOMIC_RELAXED);
            __atomic_store_n(&ranges[insert].size, size, __ATOMIC_RELAXED);
            __atomic_store_n(&ranges[insert].guest, guest, __ATOMIC_RELAXED);
            __atomic_store_n(&count, count + 1u, __ATOMIC_RELAXED);
            for (unsigned int j = 0; j < pages; ++j) {
                __UINTPTR_TYPE__ host_page = base + (__UINTPTR_TYPE__)j * PORT_TAG_PAGE_SIZE;
                __UINTPTR_TYPE__ guest_page = (__UINTPTR_TYPE__)(first + j) << PORT_TAG_PAGE_SHIFT;
                __atomic_store_n(&port_tag_pages[first + j], host_page, __ATOMIC_RELEASE);
                __atomic_store_n(&port_tag_deltas[first + j], host_page - guest_page, __ATOMIC_RELEASE);
            }
            __atomic_fetch_add(&port_tag_map_seq, 1u, __ATOMIC_RELEASE);
            unlock_map();
            return guest;
        }
    }
    unlock_map();
    return 0;
}

unsigned int port_tag_map(const void *base, __SIZE_TYPE__ size)
{
    return map_range(base, size, PORT_TAG_VIEW_START, PORT_TAG_VIEW_END, PORT_TAG_PAGE_SIZE);
}

unsigned int port_guest_map(const void *base, __SIZE_TYPE__ size, unsigned int guest, unsigned int alignment)
{
    if (guest) {
        if (guest >= PORT_TAG_VIEW_END || (guest & (PORT_TAG_PAGE_SIZE - 1)) || size > PORT_TAG_VIEW_END - guest)
            return 0;
        unsigned int end = guest + (unsigned int)((size + PORT_TAG_PAGE_SIZE - 1) & ~(__SIZE_TYPE__)(PORT_TAG_PAGE_SIZE - 1));
        return map_range(base, size, guest, end, alignment);
    }
    unsigned int result = map_range(base, size, 0x20000000u, 0xa0000000u, alignment);
    return result ? result : map_range(base, size, 0xe0000000u, PORT_TAG_VIEW_START, alignment);
}

void port_tag_unmap(unsigned int guest, __SIZE_TYPE__ size)
{
    lock_map();
    unsigned int first = guest >> PORT_TAG_PAGE_SHIFT;
    unsigned int index = lower_bound(__atomic_load_n(&port_tag_pages[first], __ATOMIC_RELAXED));
    if (index >= count || ranges[index].guest != guest || (size && ranges[index].size != size))
        __builtin_trap();
    unsigned int pages = (unsigned int)((ranges[index].size + PORT_TAG_PAGE_SIZE - 1) >> PORT_TAG_PAGE_SHIFT);
    __atomic_fetch_add(&port_tag_map_seq, 1u, __ATOMIC_ACQ_REL);
    __atomic_thread_fence(__ATOMIC_ACQ_REL);
    unsigned int new_count = count - 1u;
    __atomic_store_n(&count, new_count, __ATOMIC_RELAXED);
    for (unsigned int k = index; k < new_count; ++k) {
        __atomic_store_n(&ranges[k].base, ranges[k + 1u].base, __ATOMIC_RELAXED);
        __atomic_store_n(&ranges[k].size, ranges[k + 1u].size, __ATOMIC_RELAXED);
        __atomic_store_n(&ranges[k].guest, ranges[k + 1u].guest, __ATOMIC_RELAXED);
    }
    for (unsigned int j = 0; j < pages; ++j) {
        __atomic_store_n(&port_tag_pages[first + j], 0, __ATOMIC_RELEASE);
        __atomic_store_n(&port_tag_deltas[first + j], 0, __ATOMIC_RELEASE);
    }
    __atomic_fetch_add(&port_tag_map_seq, 1u, __ATOMIC_RELEASE);
    unlock_map();
}

unsigned int port_guest_lookup(const void *pointer)
{
    __UINTPTR_TYPE__ address = (__UINTPTR_TYPE__)pointer;
    for (;;) {
        unsigned int seq1 = __atomic_load_n(&port_tag_map_seq, __ATOMIC_ACQUIRE);
        if (seq1 & 1u) {
            port_cpu_relax();
            continue;
        }
        unsigned int n = __atomic_load_n(&count, __ATOMIC_RELAXED);
        unsigned int lo = 0, hi = n;
        while (lo < hi) {
            unsigned int mid = lo + ((hi - lo) >> 1);
            __UINTPTR_TYPE__ mid_base = __atomic_load_n(&ranges[mid].base, __ATOMIC_RELAXED);
            if (mid_base < address)
                lo = mid + 1u;
            else
                hi = mid;
        }
        unsigned int guest = 0;
        if (lo < n) {
            __UINTPTR_TYPE__ base = __atomic_load_n(&ranges[lo].base, __ATOMIC_RELAXED);
            if (base == address)
                guest = __atomic_load_n(&ranges[lo].guest, __ATOMIC_RELAXED);
        }
        if (!guest && lo > 0 && lo <= n) {
            __UINTPTR_TYPE__ prev_base = __atomic_load_n(&ranges[lo - 1u].base, __ATOMIC_RELAXED);
            __SIZE_TYPE__ prev_size = __atomic_load_n(&ranges[lo - 1u].size, __ATOMIC_RELAXED);
            if (address - prev_base < prev_size)
                guest = __atomic_load_n(&ranges[lo - 1u].guest, __ATOMIC_RELAXED) + (unsigned int)(address - prev_base);
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&port_tag_map_seq, __ATOMIC_RELAXED) == seq1)
            return guest;
    }
}

// Minidump cursors are Xbox addresses. Return the first registered span at or
// after the cursor, clipped to the allocation's real byte count.
unsigned int port_guest_next_range(unsigned int from, __UINTPTR_TYPE__ *host, unsigned int *length)
{
    unsigned int next = 0;
    lock_map();
    for (unsigned int i = 0; i < count; ++i) {
        const address_range *r = &ranges[i];
        unsigned int start = from > r->guest ? from : r->guest;
        unsigned int offset = start - r->guest;
        if (offset < r->size && (!next || start < next)) {
            next = start;
            *host = r->base + offset;
            *length = (unsigned int)(r->size - offset);
        }
    }
    unlock_map();
    return next;
}

unsigned int PORT_MS_ABI port_tag_address_of(const void *pointer)
{
    unsigned int guest = port_guest_lookup(pointer);
    if (guest)
        return guest;
    if ((__UINTPTR_TYPE__)pointer <= 0xffffffffu)
        return (unsigned int)(__UINTPTR_TYPE__)pointer;
    __builtin_trap();
}
#endif
