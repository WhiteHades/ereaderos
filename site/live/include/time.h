#pragma once
#include_next <time.h>
static inline void tzset(void) {}
/* Local time is UTC and the minutes Settings keeps: live.c. */
struct tm *page_localtime(const time_t *t, struct tm *out);
#define localtime_r page_localtime
