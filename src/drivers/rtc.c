#include "drivers/rtc.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "lib/string.h"
#include "proc/spinlock.h"

/* The CMOS chip, which has a clock and some memory. */
#define PORT_INDEX 0x70
#define PORT_DATA  0x71

#define REGISTER_SECOND   0x00
#define REGISTER_MINUTE   0x02
#define REGISTER_HOUR     0x04
#define REGISTER_DAY      0x07
#define REGISTER_MONTH    0x08
#define REGISTER_YEAR     0x09 /* without the century, which this takes to be the current one */
#define REGISTER_STATUS_A 0x0A
#define REGISTER_STATUS_B 0x0B

#define STATUS_A_UPDATING 0x80 /* the time is just changing and cannot be read */
#define STATUS_B_24_HOURS 0x02
#define STATUS_B_BINARY   0x04 /* else each half of a byte is a decimal digit */
#define HOUR_PM           0x80 /* only when counting up to 12 */

#define CENTURY  2000
#define ATTEMPTS 10000 /* an update takes about 2 ms */

static struct spinlock lock; /* protects the pair of ports */

static uint8_t read_register(uint8_t number)
{
    uint64_t flags = spin_lock(&lock);
    outb(PORT_INDEX, number);
    uint8_t value = inb(PORT_DATA);
    spin_unlock(&lock, flags);
    return value;
}

static void read_raw(struct date_time *time)
{
    time->second = read_register(REGISTER_SECOND);
    time->minute = read_register(REGISTER_MINUTE);
    time->hour = read_register(REGISTER_HOUR);
    time->day = read_register(REGISTER_DAY);
    time->month = read_register(REGISTER_MONTH);
    time->year = read_register(REGISTER_YEAR);
}

/* Read until the result is the same twice, so that it is not from the middle of an update. */
static bool read_stable(struct date_time *time)
{
    struct date_time previous = { 0 };
    bool valid = false;
    for (int i = 0; i < ATTEMPTS; i++) {
        if (read_register(REGISTER_STATUS_A) & STATUS_A_UPDATING) {
            valid = false;
            continue;
        }
        read_raw(time);
        if (valid && memcmp(time, &previous, sizeof(previous)) == 0)
            return true;
        previous = *time;
        valid = true;
    }
    return false;
}

static unsigned decode(unsigned value, uint8_t format)
{
    return format & STATUS_B_BINARY ? value : (value >> 4) * 10 + (value & 0x0F);
}

void rtc_read(struct date_time *now)
{
    struct date_time raw;
    bool valid = read_stable(&raw);
    uint8_t format = read_register(REGISTER_STATUS_B);
    *now = (struct date_time){
        .year = CENTURY + decode(raw.year, format),
        .month = decode(raw.month, format),
        .day = decode(raw.day, format),
        .hour = decode(raw.hour & ~(unsigned)HOUR_PM, format),
        .minute = decode(raw.minute, format),
        .second = decode(raw.second, format),
    };
    if (!(format & STATUS_B_24_HOURS))
        now->hour = now->hour % 12 + (raw.hour & HOUR_PM ? 12 : 0);

    if (!valid || now->year > CENTURY + 99 || now->month < 1 || now->month > 12 ||
        now->day < 1 || now->day > 31 || now->hour > 23 || now->minute > 59 || now->second > 59)
        *now = (struct date_time){ .year = 1980, .month = 1, .day = 1 };
}
