/* The kernel's touch events, as much of them as ereaderos-ui.c reads. */
#pragma once
#include <stdint.h>
#include <sys/time.h>
struct input_event { struct timeval time; uint16_t type, code; int32_t value; };
struct input_absinfo { int32_t value, minimum, maximum, fuzz, flat, resolution; };
enum { EV_SYN = 0, EV_ABS = 3, SYN_REPORT = 0, SYN_DROPPED = 3, ABS_MT_SLOT = 0x2f, ABS_MT_POSITION_X = 0x35, ABS_MT_POSITION_Y = 0x36, ABS_MT_TRACKING_ID = 0x39 };
#define EVIOCGNAME(size) 0
#define EVIOCGABS(axis) 0
#define EVIOCGMTSLOTS(size) 0
#define EVIOCGRAB 0
#define KEY_F6 64
