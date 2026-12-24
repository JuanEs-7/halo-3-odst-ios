// The controller's button bits, apart from port_input.h so that code without the game's calling convention can use them.
#ifndef PORT_INPUT_XINPUT_BUTTONS_H
#define PORT_INPUT_XINPUT_BUTTONS_H

#define PORT_XINPUT_DPAD_UP        0x0001u
#define PORT_XINPUT_DPAD_DOWN      0x0002u
#define PORT_XINPUT_DPAD_LEFT      0x0004u
#define PORT_XINPUT_DPAD_RIGHT     0x0008u
#define PORT_XINPUT_START          0x0010u
#define PORT_XINPUT_BACK           0x0020u
#define PORT_XINPUT_LEFT_THUMB     0x0040u
#define PORT_XINPUT_RIGHT_THUMB    0x0080u
#define PORT_XINPUT_LEFT_SHOULDER  0x0100u
#define PORT_XINPUT_RIGHT_SHOULDER 0x0200u
#define PORT_XINPUT_GUIDE          0x0400u // the Guide button: the system's (port/sdk/xam/xam.c), never the title's
#define PORT_XINPUT_A              0x1000u
#define PORT_XINPUT_B              0x2000u
#define PORT_XINPUT_X              0x4000u
#define PORT_XINPUT_Y              0x8000u

#endif
