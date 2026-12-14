#ifndef ECHOS_DATETIME_H
#define ECHOS_DATETIME_H
#include <echos/unistd.h>

/* SYS_RTC reports Unix seconds for a UTC hardware clock in 2000..2099. */
static inline int64_t rtc_utc(void) {
    for (int i = 0; i < 4; i++) {
        int64_t now = echos_syscall3(SYS_RTC, 0, 0, 0);
        if (now != -ECHOS_EAGAIN) return now;
        sleep_ticks(1);
    }
    return -ECHOS_EAGAIN;
}

static inline void two_digits(char *s, unsigned n) {
    s[0] = '0' + n / 10 % 10;
    s[1] = '0' + n % 10;
}

static inline bool format_utc(char out[24], int64_t now) {
    if (now < 946684800 || now >= 4102444800LL) return false;
    unsigned days = now / 86400 - 10957, year = 2000;
    while (days >= 365 + (year % 4 == 0)) {
        days -= 365 + (year % 4 == 0);
        year++;
    }
    unsigned month = 0;
    const unsigned lengths[] = {31, 28 + (year % 4 == 0), 31, 30, 31, 30,
                                31, 31, 30, 31, 30, 31};
    while (days >= lengths[month]) days -= lengths[month++];
    two_digits(out, year / 100);
    two_digits(out + 2, year);
    out[4] = out[7] = '-';
    two_digits(out + 5, month + 1);
    two_digits(out + 8, days + 1);
    out[10] = out[19] = ' ';
    two_digits(out + 11, now / 3600 % 24);
    out[13] = out[16] = ':';
    two_digits(out + 14, now / 60 % 60);
    two_digits(out + 17, now % 60);
    out[20] = 'U'; out[21] = 'T'; out[22] = 'C'; out[23] = 0;
    return true;
}
#endif
