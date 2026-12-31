// What the clock on the wall says, for `hour`, `minute`, `second` and `weekday` in formulas.
#include "viz.h"

#include <math.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

// `value` as a float that is not rounded up to the next whole number, or a clock would show 8:59 as 9:59 for a moment.
static float below_next(double value) {
    float rounded = (float)value, next = (float)floor(value) + 1;
    return rounded < next ? rounded : nextafterf(next, 0);
}

void viz_local_time(float *out, size_t count) {
    if (count < 4) return;
    int hour, minute, weekday; // from Sunday, 0
    double second;
#ifdef _WIN32
    SYSTEMTIME now;
    GetLocalTime(&now);
    hour = now.wHour, minute = now.wMinute, weekday = now.wDayOfWeek;
    second = now.wSecond + now.wMilliseconds / 1e3;
#else
    struct timespec now;
    struct tm here;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0 || !localtime_r(&now.tv_sec, &here)) return;
    hour = here.tm_hour, minute = here.tm_min, weekday = here.tm_wday;
    second = here.tm_sec + now.tv_nsec / 1e9;
#endif
    double minutes = minute + second / 60;
    out[0] = below_next(hour + minutes / 60);
    out[1] = below_next(minutes);
    out[2] = below_next(second);
    out[3] = weekday == 0 ? 7 : (float)weekday;
}
