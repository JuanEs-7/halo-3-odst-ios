// port/sdk/apple/ios: the game's window (port_window.h) over the app's CAMetalLayer, and the clock the game's frames
// are timed with, which stands still while the app is not active.
#include "platform_ios.h"
#include "../../input/port_input.h"
#include "../../runtime/port_runtime.h"
#include "../../runtime/port_window.h"

#include <pthread.h>

int PORT_MS_ABI QueryPerformanceCounter(long long *count);
void PORT_MS_ABI port_sleep_until_counter(long long counter);

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_changed = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_input_lock = PTHREAD_MUTEX_INITIALIZER;
static void *g_layer;
static unsigned int g_width, g_height, g_refresh_rate;
static unsigned long g_revision;
static int g_active, g_closed;
static long long g_suspended_at, g_suspended_ticks;

void port_ios_window_set(void *layer, unsigned int width, unsigned int height, unsigned int refresh_rate)
{
    pthread_mutex_lock(&g_lock);
    if (layer != g_layer || width != g_width || height != g_height)
        g_revision++;
    g_layer = layer;
    g_width = width;
    g_height = height;
    g_refresh_rate = refresh_rate;
    pthread_cond_broadcast(&g_changed);
    pthread_mutex_unlock(&g_lock);
}

void port_ios_window_set_active(int active)
{
    active = active != 0;
    pthread_mutex_lock(&g_lock);
    const int changed = active != g_active;
    if (changed) {
        long long now;
        QueryPerformanceCounter(&now);
        if (!active)
            g_suspended_at = now;
        else if (g_suspended_at) {
            g_suspended_ticks += now - g_suspended_at;
            g_suspended_at = 0;
        }
        g_active = active;
        pthread_cond_broadcast(&g_changed);
    }
    pthread_mutex_unlock(&g_lock);
    if (!changed)
        return;
    port_ios_audio_set_active(active);
    if (!active) {
        port_window_input_lock();
        port_input_release_all();
        port_window_input_unlock();
        port_ios_touch_update(0);
    }
}

void port_ios_window_wait(void)
{
    pthread_mutex_lock(&g_lock);
    while (!g_active && !g_closed)
        pthread_cond_wait(&g_changed, &g_lock);
    pthread_mutex_unlock(&g_lock);
}

unsigned int port_ios_window_refresh_rate(void)
{
    pthread_mutex_lock(&g_lock);
    const unsigned int rate = g_refresh_rate;
    pthread_mutex_unlock(&g_lock);
    return rate;
}

// ---- the frame clock: main_time.cpp is built with these in place of the plain counter and sleep ----

int PORT_MS_ABI port_ios_frame_counter(long long *count)
{
    long long now;
    pthread_mutex_lock(&g_lock);
    QueryPerformanceCounter(&now);
    *count = (g_suspended_at ? g_suspended_at : now) - g_suspended_ticks;
    pthread_mutex_unlock(&g_lock);
    return 1;
}

void PORT_MS_ABI port_ios_sleep_until_frame_counter(long long counter)
{
    long long frame_now, now;
    port_ios_frame_counter(&frame_now);
    if (counter <= 0 || counter <= frame_now)
        return;
    QueryPerformanceCounter(&now);
    port_sleep_until_counter(now + (counter - frame_now));
}

// ---- port_window.h ----

int port_window_system(void) { return PORT_WINDOW_SYSTEM_METAL; }
void *port_window_native_display(void) { return 0; }
int port_window_has_viewporter(void) { return 0; }

int port_window_open(const char *title, unsigned int width, unsigned int height)
{
    (void)title; (void)width; (void)height;
    pthread_mutex_lock(&g_lock);
    while (!g_layer && !g_closed)
        pthread_cond_wait(&g_changed, &g_lock);
    const int open = !g_closed;
    pthread_mutex_unlock(&g_lock);
    if (open) {
        port_window_input_lock();
        port_input_keyboard_attach(1);
        port_window_input_unlock();
    }
    return open;
}

__UINTPTR_TYPE__ port_window_native_window(void)
{
    pthread_mutex_lock(&g_lock);
    const __UINTPTR_TYPE__ layer = (__UINTPTR_TYPE__)g_layer;
    pthread_mutex_unlock(&g_lock);
    return layer;
}

void port_window_extent(unsigned int *width, unsigned int *height, unsigned long *revision)
{
    pthread_mutex_lock(&g_lock);
    if (width)
        *width = g_width;
    if (height)
        *height = g_height;
    if (revision)
        *revision = g_revision;
    pthread_mutex_unlock(&g_lock);
}

int port_window_pump(void)
{
    pthread_mutex_lock(&g_lock);
    const int open = !g_closed;
    pthread_mutex_unlock(&g_lock);
    return open;
}

int port_window_is_focused(void)
{
    pthread_mutex_lock(&g_lock);
    const int focused = g_active && !g_closed;
    pthread_mutex_unlock(&g_lock);
    return focused;
}

void port_window_close(void)
{
    pthread_mutex_lock(&g_lock);
    g_closed = 1;
    pthread_cond_broadcast(&g_changed);
    pthread_mutex_unlock(&g_lock);
    port_window_input_lock();
    port_input_keyboard_attach(0);
    port_window_input_unlock();
}

int port_window_key_code(__UINTPTR_TYPE__ host_key, __INTPTR_TYPE__ host_flags)
{
    (void)host_key; (void)host_flags;
    return 0;
}

void port_window_input_lock(void) { pthread_mutex_lock(&g_input_lock); }
void port_window_input_unlock(void) { pthread_mutex_unlock(&g_input_lock); }
// UIKit delivers input on the main thread, apart from the game's.
void port_window_poll_input(void) {}
void port_window_cursor_mode_changed(void) {}
