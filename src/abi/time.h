#pragma once

/* The date and time of day, for SYS_TIME. */
struct date_time {
    unsigned year, month, day; /* month and day count from 1 */
    unsigned hour, minute, second;
};
