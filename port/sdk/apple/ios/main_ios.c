// port/sdk/apple/ios: the game's entry and the process services (port_runtime.h) on iOS.
#include "platform_ios.h"
#include "../../input/port_input.h"
#include "../../runtime/config_host.h"
#include "../../runtime/port_config.h"
#include "../../runtime/port_runtime.h"
#include "../../runtime/port_window.h"

#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// The game's own main(), renamed by ms-retarget (port/build/ios/game-symbols.map): the app needs the name.
int PORT_MS_ABI port_game_main(void);

const port_poisoned_datum port_poison_table[1] = { { 0, 0, 0 } };
const __SIZE_TYPE__ port_poison_count = 0;

static char g_documents[1024], g_resources[1024];

void port_ios_set_directories(const char *documents, const char *resources)
{
    snprintf(g_documents, sizeof(g_documents), "%s", documents);
    snprintf(g_resources, sizeof(g_resources), "%s", resources);
}

const char *port_ios_documents_directory(void) { return g_documents; }

unsigned int port_ios_read_asset(const char *name, void *buffer, unsigned int capacity)
{
    char path[1400];
    snprintf(path, sizeof(path), "%s/%s", g_resources, name);
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    const size_t size = fread(buffer, 1, capacity, file);
    const int whole = fgetc(file) == EOF && !ferror(file);
    fclose(file);
    return whole ? (unsigned int)size : 0;
}

void port_ios_open_log(void)
{
    char path[1400], previous[1400];
    snprintf(path, sizeof(path), "%s/odst_log.txt", g_documents);
    snprintf(previous, sizeof(previous), "%s/odst_log_previous.txt", g_documents);
    rename(path, previous);
    const int log = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (log < 0)
        return;
    dup2(log, 1);
    dup2(log, 2);
    if (log > 2)
        close(log);
}

void PORT_MS_ABI port_write_error(const char *text)
{
    size_t length = strlen(text);
    while (length > 0) {
        const ssize_t written = write(2, text, length);
        if (written <= 0)
            return;
        text += written;
        length -= (size_t)written;
    }
}

void PORT_MS_ABI port_log_backtrace(void)
{
    void *frames[24];
    const int count = backtrace(frames, 24);
    for (int i = 0; i < count; i++) {
        Dl_info info;
        char line[256];
        if (dladdr(frames[i], &info) && info.dli_fbase)
            snprintf(line, sizeof(line), "port: bt #%02d: 0x%lx (%s)\n", i,
                     (unsigned long)((char *)frames[i] - (char *)info.dli_fbase), info.dli_sname ? info.dli_sname : "?");
        else
            snprintf(line, sizeof(line), "port: bt #%02d: %p\n", i, frames[i]);
        port_write_error(line);
    }
}

void PORT_MS_ABI port_exit(int code) { _exit(code); }
void PORT_MS_ABI port_run_atexit(void) {}

void port_config_host_display_mode(port_display_mode *mode)
{
    port_window_extent(&mode->width, &mode->height, 0);
    mode->hz = port_ios_window_refresh_rate();
}

static void *run_game(void *unused)
{
    (void)unused;
    pthread_setname_np("odst main");
    port_config_init();
    port_write_error("port: entering main()\n");
    const int code = port_game_main();
    port_exit_flush();
    exit(code);
}

int port_ios_start_game(const char *shader_pack)
{
    setenv("ODST_DATA", g_documents, 1);
    setenv("ODST_SHADER_PACK", shader_pack, 1);
    port_install_crash_handler();
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 8u << 20);
    pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INTERACTIVE, 0);
    const int failed = pthread_create(&thread, &attributes, run_game, 0);
    pthread_attr_destroy(&attributes);
    if (failed)
        return 0;
    pthread_detach(thread);
    return 1;
}
