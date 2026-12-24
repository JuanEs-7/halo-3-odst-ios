// port/sdk/apple/ios: controllers and touches, as controls_ios.m reports them, for port_input.h.
#include "platform_ios.h"
#include "../../input/port_input.h"
#include "../../runtime/port_window.h"

#include <pthread.h>
#include <string.h>
#include <time.h>

typedef struct {
    int connected;
    unsigned short taps; // pressed since the game's last poll
    unsigned long long last_poll;
    port_ios_gamepad state;
} pad;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pad g_pads[PORT_INPUT_USER_COUNT];
static pad g_touch;

static void update(pad *to, const port_ios_gamepad *state)
{
    to->taps |= state->buttons & ~to->state.buttons;
    to->state = *state;
}

void port_ios_pad_connect(unsigned int user, int connected)
{
    if (user >= PORT_INPUT_USER_COUNT)
        return;
    pthread_mutex_lock(&g_lock);
    memset(&g_pads[user], 0, sizeof(g_pads[user]));
    g_pads[user].connected = connected;
    pthread_mutex_unlock(&g_lock);
}

void port_ios_pad_update(unsigned int user, const port_ios_gamepad *state)
{
    if (user >= PORT_INPUT_USER_COUNT)
        return;
    pthread_mutex_lock(&g_lock);
    if (g_pads[user].connected)
        update(&g_pads[user], state);
    pthread_mutex_unlock(&g_lock);
}

void port_ios_touch_update(const port_ios_gamepad *state)
{
    static const port_ios_gamepad released;
    pthread_mutex_lock(&g_lock);
    g_touch.connected = state != 0;
    update(&g_touch, state ? state : &released);
    pthread_mutex_unlock(&g_lock);
}

int port_ios_in_play(void) { return port_input_mouse_capture(); }

void port_ios_look(double dx, double dy)
{
    port_window_input_lock();
    port_input_mouse_raw_motion(dx, dy);
    port_window_input_unlock();
}

void port_ios_pointer(int x, int y, int width, int height, int down)
{
    port_window_input_lock();
    port_input_mouse_position(x, y, width, height);
    if (down >= 0)
        port_input_mouse_button(k_port_mouse_left, down);
    port_window_input_unlock();
}

static short larger(short a, short b)
{
    return (a < 0 ? -(int)a : a) >= (b < 0 ? -(int)b : b) ? a : b;
}

static int take_taps(pad *from, unsigned long long now)
{
    const int taps = from->connected && now - from->last_poll <= PORT_INPUT_TAP_WINDOW_MS ? from->taps : 0;
    from->last_poll = now;
    from->taps = 0;
    return taps;
}

int port_input_hardware_state(unsigned long user, port_input_gamepad *out, int poll)
{
    memset(out, 0, sizeof(*out));
    if (user >= PORT_INPUT_USER_COUNT)
        return 0;
    struct timespec clock;
    clock_gettime(CLOCK_MONOTONIC, &clock);
    const unsigned long long now = (unsigned long long)clock.tv_sec * 1000 + (unsigned long long)clock.tv_nsec / 1000000;
    pthread_mutex_lock(&g_lock);
    pad *own = &g_pads[user];
    port_ios_gamepad state = own->state;
    int connected = own->connected;
    if (poll)
        state.buttons |= take_taps(own, now);
    if (user == 0) {
        const port_ios_gamepad *touch = &g_touch.state;
        connected |= g_touch.connected;
        state.buttons |= touch->buttons;
        if (poll)
            state.buttons |= take_taps(&g_touch, now);
        if (touch->left_trigger > state.left_trigger) state.left_trigger = touch->left_trigger;
        if (touch->right_trigger > state.right_trigger) state.right_trigger = touch->right_trigger;
        state.left_x = larger(state.left_x, touch->left_x);
        state.left_y = larger(state.left_y, touch->left_y);
        state.right_x = larger(state.right_x, touch->right_x);
        state.right_y = larger(state.right_y, touch->right_y);
    }
    pthread_mutex_unlock(&g_lock);
    out->buttons = state.buttons;
    out->left_trigger = state.left_trigger;
    out->right_trigger = state.right_trigger;
    out->thumb_lx = state.left_x;
    out->thumb_ly = state.left_y;
    out->thumb_rx = state.right_x;
    out->thumb_ry = state.right_y;
    return connected;
}

int port_input_hardware_vibration(unsigned long user, unsigned short left, unsigned short right)
{
    (void)left; (void)right;
    port_input_gamepad state;
    return port_input_hardware_state(user, &state, 0);
}

void port_input_hardware_shutdown(void) {}
