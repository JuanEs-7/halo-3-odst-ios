// port/sdk/apple: Darwin implementations behind port_apple_compat.h (macOS and iOS).
#include "../port_apple_compat.h"
#include "../include/linux/futex.h"
#include "../include/sys/sysinfo.h"

#include <TargetConditionals.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <fcntl.h>
#include <pthread/qos.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#include <unistd.h>

#undef pthread_cond_timedwait
#undef setpriority

// The kernel's compare-and-wait, which libpthread and libc++ use. os_sync_wait_on_address is its public form, but
// only from iOS 17.4. Not for the App Store: a sideloaded build may use it.
extern int __ulock_wait(uint32_t operation, void *address, uint64_t value, uint32_t timeout_us);
extern int __ulock_wake(uint32_t operation, void *address, uint64_t wake_value);
#define ULOCK_COMPARE_AND_WAIT 1u
#define ULOCK_WAKE_ALL 0x100u

int port_apple_futex(volatile void *word, int operation, int value, const struct timespec *timeout)
{
    if (operation == FUTEX_WAKE_PRIVATE)
        return __ulock_wake(ULOCK_COMPARE_AND_WAIT | (value == 1 ? 0u : ULOCK_WAKE_ALL), (void *)word, 0);
    uint32_t timeout_us = 0; // none
    if (timeout) {
        uint64_t us = (uint64_t)timeout->tv_sec * 1000000u + (uint64_t)(timeout->tv_nsec + 999) / 1000u;
        timeout_us = us == 0 ? 1u : us > 0xffffffffu ? 0xffffffffu : (uint32_t)us;
    }
    return __ulock_wait(ULOCK_COMPARE_AND_WAIT, (void *)word, (uint32_t)value, timeout_us) < 0 ? -1 : 0;
}

int port_apple_gettid(void) { return (int)pthread_mach_thread_np(pthread_self()); }

long port_apple_getrandom(void *buffer, unsigned long size)
{
    const unsigned long part = size > 256 ? 256 : size; // getentropy's limit
    return getentropy(buffer, part) == 0 ? (long)part : -1;
}

int port_apple_rename_exclusive(const char *from, const char *to) { return renamex_np(from, to, RENAME_EXCL); }

static int64_t until(const struct timespec *deadline)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)(deadline->tv_sec - now.tv_sec) * 1000000000 + (deadline->tv_nsec - now.tv_nsec);
}

int port_apple_sleep_until(const struct timespec *deadline)
{
    static mach_timebase_info_data_t base;
    if (base.denom == 0)
        mach_timebase_info(&base);
    const int64_t left = until(deadline);
    if (left <= 0)
        return 0;
    return mach_wait_until(mach_absolute_time() + (uint64_t)left * base.denom / base.numer) == KERN_SUCCESS ? 0 : EINTR;
}

int port_apple_cond_wait_until(pthread_cond_t *condition, pthread_mutex_t *mutex, const struct timespec *deadline)
{
    int64_t left = until(deadline);
    if (left < 0)
        left = 0;
    const struct timespec relative = { (time_t)(left / 1000000000), (long)(left % 1000000000) };
    return pthread_cond_timedwait_relative_np(condition, mutex, &relative);
}

// Darwin schedules by quality of service, and only a thread itself may change its own.
int port_apple_thread_priority(int tid, int nice_value)
{
    if (tid != 0 && tid != port_apple_gettid())
        return 0;
    return pthread_set_qos_class_self_np(nice_value < 0 ? QOS_CLASS_USER_INTERACTIVE
        : nice_value == 0 ? QOS_CLASS_USER_INITIATED : nice_value < 10 ? QOS_CLASS_DEFAULT : QOS_CLASS_UTILITY, 0);
}

int port_apple_thread_stack(pthread_t thread, pthread_attr_t *attributes)
{
    const size_t size = pthread_get_stacksize_np(thread);
    pthread_attr_init(attributes);
    return pthread_attr_setstack(attributes, (char *)pthread_get_stackaddr_np(thread) - size, size);
}

int port_apple_socket_flags(int descriptor, int flags)
{
    if (descriptor < 0)
        return descriptor;
    const int on = 1;
    setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
    if (flags & SOCK_CLOEXEC)
        fcntl(descriptor, F_SETFD, FD_CLOEXEC);
    if (flags & SOCK_NONBLOCK)
        fcntl(descriptor, F_SETFL, fcntl(descriptor, F_GETFL) | O_NONBLOCK);
    return descriptor;
}

#if TARGET_OS_IPHONE
extern size_t os_proc_available_memory(void);
#endif

int sysinfo(struct sysinfo *info)
{
    uint64_t total = 0;
    size_t size = sizeof(total);
    if (sysctlbyname("hw.memsize", &total, &size, 0, 0) != 0)
        return -1;
    info->mem_unit = 1;
    info->totalram = (unsigned long)total;
#if TARGET_OS_IPHONE
    info->freeram = os_proc_available_memory(); // what this process may still use before iOS ends it
#else
    info->freeram = (unsigned long)total / 2;
#endif
    return 0;
}

// iOS sandboxes have no shared memory objects, so the second view is made from the first one's pages.
int port_apple_map_mirrored(unsigned long size, unsigned long align, void **writable, void **readonly)
{
    unsigned char *views[2];
    for (int i = 0; i < 2; i++) {
        unsigned char *block = mmap(0, size + align, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (block == MAP_FAILED)
            return 0;
        views[i] = (unsigned char *)(((uintptr_t)block + align - 1) & ~(uintptr_t)(align - 1));
        if (views[i] != block)
            munmap(block, (size_t)(views[i] - block));
        const size_t tail = align - (size_t)(views[i] - block);
        if (tail)
            munmap(views[i] + size, tail);
    }
    vm_address_t target = (vm_address_t)views[1];
    vm_prot_t current, maximum;
    if (vm_remap(mach_task_self(), &target, size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
            (vm_address_t)views[0], FALSE, &current, &maximum, VM_INHERIT_NONE) != KERN_SUCCESS ||
        mprotect(views[1], size, PROT_READ) != 0)
        return 0;
    *writable = views[0];
    *readonly = views[1];
    return 1;
}

#undef pthread_create
int port_apple_thread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*entry)(void *), void *argument)
{
    if (attributes)
        return pthread_create(thread, attributes, entry, argument);
    pthread_attr_t own;
    pthread_attr_init(&own);
    pthread_attr_setstacksize(&own, 2u << 20);
    const int error = pthread_create(thread, &own, entry, argument);
    pthread_attr_destroy(&own);
    return error;
}
