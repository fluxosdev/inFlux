#pragma once

/* The clock that runs on when the computer is off. */

struct date_time {
    unsigned year, month, day; /* month and day count from 1 */
    unsigned hour, minute, second;
};

/* Get the current date and time. Without a usable clock, it is the start of 1980. */
void rtc_read(struct date_time *now);
