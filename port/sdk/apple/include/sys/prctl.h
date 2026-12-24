// Darwin stand-in: thread timer slack has no equivalent, and the runtime only lowers it.
#pragma once
#define PR_SET_TIMERSLACK 29
#define prctl(...) 0
