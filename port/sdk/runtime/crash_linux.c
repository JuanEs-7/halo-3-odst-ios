// port/sdk/runtime (Linux host): reports for headless runs, as on Windows. Resolve the addresses with the link map
// (BUILD_DIR/stage1/halo3.map); the stage-1 build keeps frame pointers.
//   poison    a fault on a poisoned datum (stub_report.c) is reported by name, not as a crash;
//   crash     on SIGSEGV, SIGBUS, SIGILL or SIGFPE, prints the signal, the faulting address and the return addresses
//             along the frame-pointer chain, then exits with 6;
//   watchdog  PORT_WATCHDOG=SECONDS: after that long, samples the main thread five times, 200 ms apart, then exits
//             with 8.
#define _GNU_SOURCE
#ifdef __APPLE__
#define _XOPEN_SOURCE 700 // ucontext.h
#endif
#include "port_runtime.h"

#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <dlfcn.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif

static void port_write_hex(unsigned long value)
{
    char text[3 + sizeof(value) * 2] = "0x";
    for (int i = sizeof(text) - 2; i >= 2; i--, value >>= 4)
        text[i] = "0123456789abcdef"[value & 15];
    port_write_error(text);
}

// A frame is followed only while its two words are mapped: mincore fails with ENOMEM on an unmapped page.
static int port_readable(const void *address)
{
#ifdef __APPLE__
    // Darwin's mincore succeeds there. The kernel's copy fails without a fault.
    unsigned long word;
    vm_size_t size = sizeof(word);
    return vm_read_overwrite(mach_task_self(), (vm_address_t)address, sizeof(word), (vm_address_t)&word, &size) == KERN_SUCCESS;
#else
    unsigned char resident;
    unsigned long page_size = (unsigned long)getpagesize();
    void *page = (void *)((unsigned long)address & ~(page_size - 1));
    return mincore(page, page_size, &resident) == 0;
#endif
}

static unsigned long port_image_base;

#if defined(__aarch64__)
#ifdef __APPLE__
#define PORT_ARM64_PC(uc) __darwin_arm_thread_state64_get_pc((uc)->uc_mcontext->__ss)
#define PORT_ARM64_SP(uc) __darwin_arm_thread_state64_get_sp((uc)->uc_mcontext->__ss)
#define PORT_ARM64_FP(uc) __darwin_arm_thread_state64_get_fp((uc)->uc_mcontext->__ss)
#define PORT_ARM64_LR(uc) __darwin_arm_thread_state64_get_lr((uc)->uc_mcontext->__ss)
#else
#define PORT_ARM64_PC(uc) ((uc)->uc_mcontext.pc)
#define PORT_ARM64_SP(uc) ((uc)->uc_mcontext.sp)
#define PORT_ARM64_FP(uc) ((uc)->uc_mcontext.regs[29])
#define PORT_ARM64_LR(uc) ((uc)->uc_mcontext.regs[30])
#endif

static void port_write_arm64_registers(const ucontext_t *uc)
{
    // The game and NDK compilers lay out their saved frame registers
    // differently. Use the signal context for a reliable initial report.
    port_write_error("port: PC ");
    port_write_hex(PORT_ARM64_PC(uc));
    port_write_error(", SP ");
    port_write_hex(PORT_ARM64_SP(uc));
    port_write_error(", X29 ");
    port_write_hex(PORT_ARM64_FP(uc));
    port_write_error(", LR ");
    port_write_hex(PORT_ARM64_LR(uc));
    port_write_error(", image base ");
    port_write_hex(port_image_base);
    port_write_error("\n");
}

#ifdef __APPLE__
// An address as image+offset (Halo3ODST.map resolves the app's), with the nearest name dyld knows. System frames sign
// their return addresses; "hint #7" is xpaclri, which strips the signature.
static void port_write_location(unsigned long address)
{
    register unsigned long link __asm__("x30") = address;
    __asm__("hint #7" : "+r"(link));
    address = link;
    port_write_error("port:   ");
    Dl_info info;
    if (!dladdr((const void *)address, &info) || !info.dli_fname) {
        port_write_hex(address);
    } else {
        const char *name = strrchr(info.dli_fname, '/');
        port_write_error(name ? name + 1 : info.dli_fname);
        port_write_error("+");
        port_write_hex(address - (unsigned long)info.dli_fbase);
        if (info.dli_sname) {
            port_write_error(" ");
            port_write_error(info.dli_sname);
        }
    }
    port_write_error("\n");
}

// Darwin's ABI keeps the frame-pointer chain everywhere.
static void port_write_arm64_frames(const ucontext_t *uc)
{
    char thread[64] = "";
    pthread_getname_np(pthread_self(), thread, sizeof(thread));
    port_write_error("port: thread \"");
    port_write_error(thread);
    port_write_error("\", frames:\n");
    port_write_location(PORT_ARM64_PC(uc));
    port_write_location(PORT_ARM64_LR(uc));
    const unsigned long *frame = (const unsigned long *)PORT_ARM64_FP(uc);
    for (int depth = 0; depth < 48 && frame && ((unsigned long)frame & 7) == 0 && port_readable(frame) &&
                        port_readable(frame + 1); depth++) {
        port_write_location(frame[1]);
        const unsigned long *next = (const unsigned long *)frame[0];
        if (next <= frame)
            break;
        frame = next;
    }
}
#endif
#else
static void port_write_frames(unsigned long eip, unsigned long ebp)
{
    port_write_error("port: at ");
    port_write_hex(eip);
    port_write_error(", image base ");
    port_write_hex(port_image_base);
    port_write_error(", frames:");
    unsigned long *frame = (unsigned long *)ebp;
    for (int depth = 0; depth < 24 && frame != 0 && ((unsigned long)frame & 3) == 0 && port_readable(frame)
         && port_readable(frame + 1); depth++) {
        port_write_error(" ");
        port_write_hex(frame[1]);
        frame = (unsigned long *)frame[0];
    }
    port_write_error("\n");
}
#endif

#if defined(__aarch64__)
#define PORT_CONTEXT_SP(uc) PORT_ARM64_SP(uc)
#else
#if defined(__x86_64__)
#define PORT_REG_IP REG_RIP
#define PORT_REG_BP REG_RBP
#define PORT_REG_SP REG_RSP
#else
#define PORT_REG_IP REG_EIP
#define PORT_REG_BP REG_EBP
#define PORT_REG_SP REG_ESP
#endif
#define PORT_CONTEXT_IP(uc) ((uc)->uc_mcontext.gregs[PORT_REG_IP])
#define PORT_CONTEXT_BP(uc) ((uc)->uc_mcontext.gregs[PORT_REG_BP])
#define PORT_CONTEXT_SP(uc) ((uc)->uc_mcontext.gregs[PORT_REG_SP])
#endif

static void port_crash_handler(int signal_number, siginfo_t *info, void *context)
{
    if (signal_number == SIGSEGV && port_poisoned_access(info->si_addr))
        return; // the datum is accessible now: the access runs again
    const ucontext_t *uc = (const ucontext_t *)context;
    port_write_error("port: signal ");
    port_write_error(signal_number == SIGSEGV ? "SIGSEGV" : signal_number == SIGBUS ? "SIGBUS"
                     : signal_number == SIGILL ? "SIGILL" : signal_number == SIGFPE ? "SIGFPE"
                     : signal_number == SIGABRT ? "SIGABRT" : signal_number == SIGTRAP ? "SIGTRAP" : "SIGNAL");
    port_write_error(" at address ");
    port_write_hex((unsigned long)info->si_addr);
    port_write_error("\n");
#if defined(__aarch64__)
    port_write_arm64_registers(uc);
#ifdef __APPLE__
    port_write_arm64_frames(uc);
#endif
#else
    port_write_frames((unsigned long)PORT_CONTEXT_IP(uc), (unsigned long)PORT_CONTEXT_BP(uc));
#endif
    // the words at the stack pointer: a call through a bad pointer leaves its caller's return address on top, where
    // the frame chain (EBP/RBP) has nothing to show
    unsigned long *stack = (unsigned long *)PORT_CONTEXT_SP(uc);
    port_write_error("port: stack:");
    for (int i = 0; i < 16 && port_readable(stack + i); i++) {
        port_write_error(" ");
        port_write_hex(stack[i]);
    }
    port_write_error("\n");
    port_exit(6);
}

// The watchdog interrupts the main thread with SIGPROF; the handler prints where it is.
static pthread_t port_main_thread;
static unsigned int port_watchdog_seconds;

static void port_sample_handler(int signal_number, siginfo_t *info, void *context)
{
    (void)signal_number; (void)info;
    const ucontext_t *uc = (const ucontext_t *)context;
#if defined(__aarch64__)
    port_write_arm64_registers(uc);
#else
    port_write_frames((unsigned long)PORT_CONTEXT_IP(uc), (unsigned long)PORT_CONTEXT_BP(uc));
#endif
}

static void *port_watchdog(void *parameter)
{
    (void)parameter;
    sleep(port_watchdog_seconds);
    port_write_error("port: watchdog: main thread samples\n");
    for (int sample = 0; sample < 5; sample++) {
        pthread_kill(port_main_thread, SIGPROF);
        usleep(200000);
    }
    port_exit(8);
    return 0;
}

static void port_on_signal(int signal_number, void (*handler)(int, siginfo_t *, void *))
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(signal_number, &action, 0);
}

void port_install_crash_handler(void)
{
    Dl_info image;
    if (dladdr((const void *)port_install_crash_handler, &image))
        port_image_base = (unsigned long)image.dli_fbase;
    // An alternate signal stack, so a stack overflow is reported too.
    static unsigned char alternate_stack[64 * 1024];
    stack_t stack = {.ss_sp = alternate_stack, .ss_size = sizeof(alternate_stack)};
    sigaltstack(&stack, 0);
    signal(SIGPIPE, SIG_IGN);
    port_on_signal(SIGSEGV, port_crash_handler);
    port_on_signal(SIGBUS, port_crash_handler);
    port_on_signal(SIGILL, port_crash_handler);
    port_on_signal(SIGFPE, port_crash_handler);
    port_on_signal(SIGABRT, port_crash_handler);
    port_on_signal(SIGTRAP, port_crash_handler);
    const char *seconds = getenv("PORT_WATCHDOG");
    if (seconds == 0 || atoi(seconds) <= 0)
        return;
    port_watchdog_seconds = (unsigned int)atoi(seconds);
    port_main_thread = pthread_self();
    port_on_signal(SIGPROF, port_sample_handler);
    pthread_t watchdog;
    pthread_create(&watchdog, 0, port_watchdog, 0);
}

void *port_thread_altstack_enter(void)
{
    const size_t size = 64 * 1024;
    void *buf = malloc(size);
    if (!buf)
        return 0;
    stack_t stack = {.ss_sp = buf, .ss_size = size, .ss_flags = 0};
    if (sigaltstack(&stack, 0) != 0) {
        free(buf);
        return 0;
    }
    return buf;
}

void port_thread_altstack_leave(void *buf)
{
    if (!buf)
        return;
    stack_t disable = {.ss_sp = 0, .ss_size = 0, .ss_flags = SS_DISABLE};
    sigaltstack(&disable, 0);
    free(buf);
}

void port_set_page_access(void *address, unsigned long size, int accessible)
{
    port_set_page_protection(address, size, accessible ? PORT_ACCESS_READ_WRITE : PORT_ACCESS_NONE);
}

void port_set_page_protection(void *address, unsigned long size, int access)
{
    // mprotect takes whole pages: round the range out.
    unsigned long mask = (unsigned long)getpagesize() - 1;
    unsigned long first = (unsigned long)address & ~mask;
    unsigned long end = ((unsigned long)address + size + mask) & ~mask;
    int protect = access == PORT_ACCESS_NONE ? PROT_NONE : access == PORT_ACCESS_READ ? PROT_READ : PROT_READ | PROT_WRITE;
    mprotect((void *)first, end - first, protect);
}
