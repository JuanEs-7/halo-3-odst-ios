// port/sdk/apple: the few Linux interfaces the shared host runtime (port/sdk/*/*_linux.c) uses that Darwin spells
// differently. Force-included into every host unit built for macOS or iOS, so those files stay as they are.
#ifndef PORT_APPLE_COMPAT_H
#define PORT_APPLE_COMPAT_H
#if defined(__APPLE__) && !defined(__ASSEMBLER__)

#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif
int port_apple_futex(volatile void *word, int operation, int value, const struct timespec *timeout);
int port_apple_gettid(void);
long port_apple_getrandom(void *buffer, unsigned long size);
int port_apple_rename_exclusive(const char *from, const char *to);
int port_apple_sleep_until(const struct timespec *deadline);
int port_apple_cond_wait_until(pthread_cond_t *condition, pthread_mutex_t *mutex, const struct timespec *deadline);
int port_apple_thread_priority(int tid, int nice_value);
// pthread_create with a 2 MB stack when no attributes are given: Darwin's default is 512 KB, Linux's 8 MB.
int port_apple_thread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*entry)(void *), void *argument);
int port_apple_thread_stack(pthread_t thread, pthread_attr_t *attributes);
// Applies SOCK_NONBLOCK and SOCK_CLOEXEC, which Darwin takes through fcntl, and silences SIGPIPE.
int port_apple_socket_flags(int descriptor, int flags);
// Maps [size] bytes at an [align] boundary twice: writable, and as a read-only view of the same pages.
int port_apple_map_mirrored(unsigned long size, unsigned long align, void **writable, void **readonly);
#ifdef __cplusplus
}
#endif

// Linux's CLOCK_MONOTONIC stops while the device sleeps. Darwin's keeps counting, and its UPTIME_RAW does not.
#undef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC CLOCK_UPTIME_RAW

// syscall(SYS_name, args...) becomes a call to the matching wrapper.
#define SYS_futex(word, operation, value, timeout, word2, value3) \
    port_apple_futex((word), (operation), (int)(value), (const struct timespec *)(timeout))
#define SYS_gettid() port_apple_gettid()
#define SYS_getrandom(buffer, size, flags) port_apple_getrandom((buffer), (size))
#define SYS_renameat2(from_dir, from, to_dir, to, flags) port_apple_rename_exclusive((from), (to))
#define syscall(name, ...) name(__VA_ARGS__)
#define RENAME_NOREPLACE 1

// Every condition variable in the runtime waits against CLOCK_MONOTONIC, which Darwin's cannot be told to use.
#define pthread_condattr_setclock(attributes, clock) ((void)(attributes), 0)
#define pthread_cond_timedwait port_apple_cond_wait_until

#define TIMER_ABSTIME 1
#define clock_nanosleep(clock, flags, deadline, remaining) port_apple_sleep_until(deadline)

#define pthread_create port_apple_thread_create
#define pthread_getattr_np port_apple_thread_stack

// File times and 64-bit file calls.
#define st_atim st_atimespec
#define st_mtim st_mtimespec
#define st_ctim st_ctimespec
#define O_LARGEFILE 0
#define off64_t off_t
#define stat64 stat
#define fstat64 fstat
#define pread64 pread
#define pwrite64 pwrite
#define renameat2(from_dir, from, to_dir, to, flags) port_apple_rename_exclusive((from), (to))

// Flags of socket()'s type argument, outside the values Darwin uses. PORT_SOCKET strips and applies them.
#define SOCK_NONBLOCK 0x10000
#define SOCK_CLOEXEC 0x20000
#define PORT_SOCKET(function, domain, type, protocol) \
    port_apple_socket_flags((function)((domain), (type) & 0xffff, (protocol)), (type) & ~0xffff)


// Linux sets the nice value of one thread. Darwin's setpriority would act on a process.
#define setpriority(which, tid, nice_value) port_apple_thread_priority((int)(tid), (nice_value))

#endif
#endif
