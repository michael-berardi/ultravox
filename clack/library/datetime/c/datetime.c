#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include <time.h>
#include "clack_rt.h"

int64_t clk_dt_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

/* Seconds east of UTC in the local zone (TZ) at that instant. */
int64_t clk_dt_offset(int64_t secs) {
    time_t t = (time_t)secs;
    struct tm tm;
    tzset();
    return localtime_r(&t, &tm) ? (int64_t)tm.tm_gmtoff : 0;
}

ClackString clk_dt_zone(int64_t secs) {
    time_t t = (time_t)secs;
    struct tm tm;
    tzset();
    if (!localtime_r(&t, &tm) || !tm.tm_zone) return clack_str_new();
    return clack_str_from_cstr(tm.tm_zone);
}
