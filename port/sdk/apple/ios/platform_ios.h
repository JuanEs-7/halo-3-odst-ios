// port/sdk/apple/ios: what the app's UIKit side (*.m) and the game's host runtime (*.c, *.cpp) ask of each other.
// Plain C with the platform's calling convention and none of the game's headers, so either compiler can read it.
#ifndef PORT_PLATFORM_IOS_H
#define PORT_PLATFORM_IOS_H

#ifdef __cplusplus
extern "C" {
#endif

// ---- files (main_ios.c) ----

// Documents holds everything the player supplies or may edit: default.xex, maps/, the shader pack, halo3_odst.ini,
// saves and odst_log.txt. resources is the app bundle. Both are set before anything else runs.
void port_ios_set_directories(const char *documents, const char *resources);
const char *port_ios_documents_directory(void);
// Reads a file of the app bundle whole. Returns its size, or 0.
unsigned int port_ios_read_asset(const char *name, void *buffer, unsigned int capacity);
// Sends stdout and stderr, and with them the port's log, to Documents/odst_log.txt.
void port_ios_open_log(void);
// Starts the game on a thread of its own. Returns 0 on failure. Once per process.
int port_ios_start_game(const char *shader_pack);

// ---- the window (window_ios.c) ----

// The CAMetalLayer and its size in pixels. Called again whenever the size changes.
void port_ios_window_set(void *layer, unsigned int width, unsigned int height, unsigned int refresh_rate);
// 0 while iOS shows something else over the app or has it in the background: the game stands still.
void port_ios_window_set_active(int active);
// Blocks the caller while the app is not active.
void port_ios_window_wait(void);
unsigned int port_ios_window_refresh_rate(void);
// Held around every port_input.h report, which comes from another thread than the game's polls (input/keyboard_mouse.c).
void port_window_input_lock(void);
void port_window_input_unlock(void);

// ---- input (input_ios.c) ----

typedef struct port_ios_gamepad {
    unsigned short buttons; // PORT_XINPUT_*
    unsigned char left_trigger, right_trigger;
    short left_x, left_y, right_x, right_y;
} port_ios_gamepad;

void port_ios_pad_connect(unsigned int user, int connected);
void port_ios_pad_update(unsigned int user, const port_ios_gamepad *state);
// The on-screen controls, merged into player one's controller. A null state takes them away.
void port_ios_touch_update(const port_ios_gamepad *state);
// Whether the player is in play (touches aim and move) and not in a menu (touches point).
int port_ios_in_play(void);
// Turns the view, in counts of raw mouse motion.
void port_ios_look(double dx, double dy);
// The menus' pointer, in the coordinates of a width x height view. down: 1 pressed, 0 released, -1 unchanged.
void port_ios_pointer(int x, int y, int width, int height, int down);

// ---- sound (audio_ios.m) ----

void port_ios_audio_set_active(int active);

// ---- the player's disc (disc_import.c) ----

// Returns 0 to cancel. total is in bytes.
typedef int (*port_ios_progress)(void *context, const char *file, unsigned long long done, unsigned long long total);
// Copies the game's files into root out of path: an Xbox 360 disc image, or a folder with a disc that a console installed
// to a USB drive. Returns 1, or 0 with a message in error.
int port_ios_import_disc(const char *path, const char *root, port_ios_progress progress, void *context,
                         char *error, unsigned long error_size);
// Finishes or clears away an import that was cut short.
void port_ios_import_recover(const char *root);
// Whether root holds the files the game cannot start without.
int port_ios_import_complete(const char *root);
// Whether path is a whole Performance shader pack.
int port_ios_shader_pack_valid(const char *path);

#ifdef __cplusplus
}
#endif

#endif
