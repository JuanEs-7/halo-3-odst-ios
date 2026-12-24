#include "hd_font.h"
#include "../online/keyboard_ui_host.h"
#include "../xam/clipboard.h"
#include "../xam/guide_host.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

// The in-game guide, keyboard, and glyph atlas provide these features on Android.
int guide_host_show(unsigned long session) { (void)session; return 0; }
void guide_host_wake(void) {}

typedef struct {
    void (*entry)(void *);
    void *argument;
} guide_thread_start;

static void *guide_worker(void *parameter)
{
    guide_thread_start start = *(guide_thread_start *)parameter;
    free(parameter);
    start.entry(start.argument);
    return 0;
}

int guide_host_thread_start(void (*entry)(void *), void *argument)
{
    guide_thread_start *start = malloc(sizeof(*start));
    if (!start)
        return 0;
    *start = (guide_thread_start){entry, argument};
    pthread_t thread;
    if (pthread_create(&thread, 0, guide_worker, start) != 0) {
        free(start);
        return 0;
    }
    pthread_detach(thread);
    return 1;
}

PORT_MS_ABI int keyboard_ui_host_show(keyboard_ui_host_request *request)
{
    (void)request;
    return 0;
}

PORT_MS_ABI int keyboard_ui_host_scripted_text(char *utf8, unsigned int capacity)
{
    const char *text = getenv("ODST_KBD_TEXT");
    if (!text || !capacity)
        return 0;
    size_t length = strlen(text);
    if (length >= capacity)
        length = capacity - 1;
    memcpy(utf8, text, length);
    utf8[length] = 0;
    return 1;
}

#if !defined(__APPLE__) || defined(PORT_IOS)
int port_clipboard_host_set(const char *text) { (void)text; return 0; }
int port_clipboard_host_get(char *text, unsigned long capacity) { (void)text; (void)capacity; return 0; }

PORT_MS_ABI int port_hd_font_available(void) { return 0; }

PORT_MS_ABI int port_hd_font_metrics(e_port_hd_font_family family, uint32_t height,
                                    int32_t *ascender, int32_t *descender, int32_t *line_height)
{
    (void)family; (void)height; (void)ascender; (void)descender; (void)line_height;
    return 0;
}

PORT_MS_ABI int port_hd_font_glyph(e_port_hd_font_family family, uint32_t height, uint32_t codepoint,
                                  s_port_hd_glyph *glyph, uint8_t *alpha, uint32_t capacity)
{
    (void)family; (void)height; (void)codepoint; (void)glyph; (void)alpha; (void)capacity;
    return 0;
}
#endif
