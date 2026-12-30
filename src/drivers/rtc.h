#pragma once

#include "abi/time.h"

/* The clock that runs on when the computer is off. */

/* Get the current date and time. Without a usable clock, it is the start of 1980. */
void rtc_read(struct date_time *now);
