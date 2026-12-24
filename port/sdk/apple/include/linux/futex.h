// Darwin stand-in: the operations port_apple_futex (port/sdk/apple/port_apple.c) knows.
#pragma once
#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129
