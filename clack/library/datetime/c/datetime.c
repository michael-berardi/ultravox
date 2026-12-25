#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include <time.h>
#include "clack_rt.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>

/* 100-ns intervals between 1601-01-01 and 1970-01-01. */
static const int64_t WIN_EPOCH_100NS = 116444736000000000LL;

int64_t clk_dt_now_ns(void) {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    return (int64_t)(t - (uint64_t)WIN_EPOCH_100NS) * 100;
}

static int64_t days_from_ymd(int y, int m, int d) {
    y -= (m <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static int64_t systime_to_unix_secs(const SYSTEMTIME *st) {
    int64_t days = days_from_ymd(st->wYear, st->wMonth, st->wDay);
    return days * 86400 + (int64_t)st->wHour * 3600 + (int64_t)st->wMinute * 60 + (int64_t)st->wSecond;
}

static bool unix_secs_to_systime(int64_t secs, SYSTEMTIME *out) {
    int64_t t100 = secs * 10000000LL + WIN_EPOCH_100NS;
    if (t100 < 0) return false;
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)((uint64_t)t100 & 0xffffffffULL);
    ft.dwHighDateTime = (DWORD)((uint64_t)t100 >> 32);
    return FileTimeToSystemTime(&ft, out) != 0;
}

/* Seconds east of UTC in the local zone at `secs`. Honors POSIX TZ when set; otherwise Windows local TZ. */
int64_t clk_dt_offset(int64_t secs) {
    const char *tz = getenv("TZ");
    if (tz && *tz) {
        _tzset();
        __time64_t t = (__time64_t)secs;
        struct tm loc, utc;
        if (_localtime64_s(&loc, &t) == 0 && _gmtime64_s(&utc, &t) == 0) {
            int64_t l = days_from_ymd(loc.tm_year + 1900, loc.tm_mon + 1, loc.tm_mday) * 86400
                      + loc.tm_hour * 3600 + loc.tm_min * 60 + loc.tm_sec;
            int64_t u = days_from_ymd(utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday) * 86400
                      + utc.tm_hour * 3600 + utc.tm_min * 60 + utc.tm_sec;
            return l - u;
        }
    }
    SYSTEMTIME utc_st, loc_st;
    if (!unix_secs_to_systime(secs, &utc_st)) {
        TIME_ZONE_INFORMATION tzi;
        if (GetTimeZoneInformation(&tzi) == TIME_ZONE_ID_INVALID) return 0;
        return -(int64_t)tzi.Bias * 60;
    }
    TIME_ZONE_INFORMATION tzi;
    bool have_tzi = GetTimeZoneInformationForYear(utc_st.wYear, NULL, &tzi) != 0;
    if (!have_tzi) {
        if (GetTimeZoneInformation(&tzi) == TIME_ZONE_ID_INVALID) return 0;
    }
    if (!SystemTimeToTzSpecificLocalTime(&tzi, &utc_st, &loc_st)) return -(int64_t)tzi.Bias * 60;
    return systime_to_unix_secs(&loc_st) - systime_to_unix_secs(&utc_st);
}

ClackString clk_dt_zone(int64_t secs) {
    const char *tz = getenv("TZ");
    if (tz && *tz) {
        _tzset();
        __time64_t t = (__time64_t)secs;
        struct tm loc;
        if (_localtime64_s(&loc, &t) == 0) {
            const char *name = _tzname[loc.tm_isdst > 0 ? 1 : 0];
            return name ? clack_str_from_cstr(name) : clack_str_new();
        }
    }
    SYSTEMTIME utc_st;
    TIME_ZONE_INFORMATION tzi;
    if (unix_secs_to_systime(secs, &utc_st)) {
        if (!GetTimeZoneInformationForYear(utc_st.wYear, NULL, &tzi)) {
            if (GetTimeZoneInformation(&tzi) == TIME_ZONE_ID_INVALID) return clack_str_new();
        }
    } else if (GetTimeZoneInformation(&tzi) == TIME_ZONE_ID_INVALID) {
        return clack_str_new();
    }
    int64_t off = clk_dt_offset(secs);
    int64_t dst_off = -((int64_t)tzi.Bias + (int64_t)tzi.DaylightBias) * 60;
    const WCHAR *wname = (tzi.DaylightDate.wMonth != 0 && off == dst_off) ? tzi.DaylightName : tzi.StandardName;
    char buf[128];
    int n = WideCharToMultiByte(CP_UTF8, 0, wname, -1, buf, (int)sizeof buf, NULL, NULL);
    if (n <= 1) return clack_str_new();
    return clack_str_from_cstr(buf);
}

#else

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

#endif
