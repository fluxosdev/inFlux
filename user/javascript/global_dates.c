#include "engine.h"

/* Date. The system does not know in which part of the world it is, so the local time is UTC. */

#define DAY      86400000.0
#define MAX_TIME 8.64e15

static const char *const day_names[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday",
                                         "Friday", "Saturday" };
static const char *const month_names[] = { "January", "February", "March", "April", "May", "June",
                                           "July", "August", "September", "October", "November",
                                           "December" };

enum { PART_YEAR, PART_MONTH, PART_DAY, PART_HOUR, PART_MINUTE, PART_SECOND, PART_MILLISECOND,
       PART_WEEKDAY, PARTS };

/* --- Calculating --------------------------------------------------------------------- */

/* The days from 1970 to the first day of a month, which can also be before or after the year. */
static double days_to_month(double year, double month)
{
    year += floor(month / 12);
    int index = (int)(month - 12 * floor(month / 12));
    /* Years start in March here, so that the day that only some have is the last one. */
    year -= index < 2;
    double era = floor(year / 400), in_era = year - 400 * era;
    int day = (153 * ((index + 10) % 12) + 2) / 5;
    return era * 146097 + in_era * 365 + floor(in_era / 4) - floor(in_era / 100) + day - 719468;
}

static double make_time(const double parts[PARTS])
{
    double sum = 0;
    for (int i = 0; i <= PART_MILLISECOND; i++)
        sum += parts[i];
    if (!isfinite(sum) || fabs(parts[PART_YEAR]) > 400000 || fabs(parts[PART_MONTH]) > 5000000)
        return NAN;
    double days = days_to_month(parts[PART_YEAR], parts[PART_MONTH]) + parts[PART_DAY] - 1;
    double time = days * DAY + parts[PART_HOUR] * 3600000 + parts[PART_MINUTE] * 60000 +
                  parts[PART_SECOND] * 1000 + parts[PART_MILLISECOND];
    return fabs(time) <= MAX_TIME ? time : NAN;
}

static void split_time(double time, int parts[PARTS])
{
    double day = floor(time / DAY);
    int rest = (int)(time - day * DAY);
    parts[PART_HOUR] = rest / 3600000;
    parts[PART_MINUTE] = rest / 60000 % 60;
    parts[PART_SECOND] = rest / 1000 % 60;
    parts[PART_MILLISECOND] = rest % 1000;
    parts[PART_WEEKDAY] = (int)(day + 4 - 7 * floor((day + 4) / 7));
    int year = (int)floor((day + 719468) / 365.2425) + 1, month = 0;
    while (days_to_month(year, 0) > day)
        year--;
    while (month < 11 && days_to_month(year, month + 1) <= day)
        month++;
    parts[PART_YEAR] = year;
    parts[PART_MONTH] = month;
    parts[PART_DAY] = (int)(day - days_to_month(year, month)) + 1;
}

static double now(void)
{
    static uint64_t start;
    static double start_time;
    struct date_time date;
    if (!start_time && current_time(&date) == 0) {
        start = uptime();
        start_time = make_time((double[PARTS]){ date.year, date.month - 1.0, date.day, date.hour,
                                                date.minute, date.second });
    }
    return start_time + (double)(uptime() - start);
}

/* --- Reading texts ------------------------------------------------------------------------ */

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

/* Read exactly so many digits. */
static bool read_digits(const char **at, int count, double *value)
{
    *value = 0;
    for (int i = 0; i < count; i++, ++*at) {
        if (!is_digit(**at))
            return false;
        *value = 10 * *value + (**at - '0');
    }
    return true;
}

/* A time zone, such as Z or +01:00. */
static bool read_zone(const char **at, double *minutes)
{
    double hours, rest = 0;
    *minutes = 0;
    if (**at == 'Z') {
        ++*at;
        return true;
    }
    if (**at != '+' && **at != '-')
        return true;
    int sign = *(*at)++ == '-' ? -1 : 1;
    if (!read_digits(at, 2, &hours))
        return false;
    *at += **at == ':';
    if (is_digit(**at) && !read_digits(at, 2, &rest))
        return false;
    *minutes = sign * (60 * hours + rest);
    return true;
}

/* Such as 2026-12-31T23:59:59.000Z, or the start of that. */
static bool read_iso(const char *at, double parts[PARTS], double *zone)
{
    int sign = *at == '-' ? -1 : 1;
    bool is_long = *at == '-' || *at == '+';
    at += is_long;
    if (!read_digits(&at, is_long ? 6 : 4, &parts[PART_YEAR]))
        return false;
    parts[PART_YEAR] *= sign;
    parts[PART_MONTH] = 1;
    parts[PART_DAY] = 1;
    for (int i = PART_MONTH; i <= PART_DAY && *at == '-'; i++) {
        at++;
        if (!read_digits(&at, 2, &parts[i]))
            return false;
    }
    if (parts[PART_MONTH] < 1 || parts[PART_MONTH] > 12 || parts[PART_DAY] < 1 ||
        parts[PART_DAY] > 31)
        return false;
    parts[PART_MONTH]--;
    if (*at == 'T' || (*at == ' ' && is_digit(at[1]))) {
        at++;
        if (!read_digits(&at, 2, &parts[PART_HOUR]) || *at++ != ':' ||
            !read_digits(&at, 2, &parts[PART_MINUTE]))
            return false;
        if (*at == ':') {
            at++;
            if (!read_digits(&at, 2, &parts[PART_SECOND]))
                return false;
        }
        if (*at == '.') {
            double factor = 100;
            for (at++; is_digit(*at); at++, factor /= 10)
                parts[PART_MILLISECOND] += (*at - '0') * factor;
            parts[PART_MILLISECOND] = floor(parts[PART_MILLISECOND]);
        }
    }
    return read_zone(&at, zone) && *at == '\0';
}

/* Any other way to write it, such as Jan 2 2026 10:00 or Fri, 2 Jan 2026 10:00:00 GMT or
 * 1/2/2026. */
static bool read_free(const char *at, double parts[PARTS], double *zone)
{
    int numbers = 0;
    bool has_month = false, has_year = false;
    while (*at) {
        if ((*at | 32) >= 'a' && (*at | 32) <= 'z') {
            char word[4] = { 0 };
            int length = 0;
            for (; (*at | 32) >= 'a' && (*at | 32) <= 'z'; at++) {
                if (length < 3)
                    word[length] = (char)(*at | 32);
                length++;
            }
            if (strcmp(word, "pm") == 0 && parts[PART_HOUR] < 12)
                parts[PART_HOUR] += 12;
            if (strcmp(word, "am") == 0 && parts[PART_HOUR] == 12)
                parts[PART_HOUR] = 0;
            for (int i = 0; i < 12 && length >= 3; i++) {
                if ((month_names[i][0] | 32) == word[0] && month_names[i][1] == word[1] &&
                    month_names[i][2] == word[2]) {
                    parts[PART_MONTH] = i;
                    has_month = true;
                }
            }
        } else if (is_digit(*at)) {
            double number = 0;
            int length = 0;
            for (; is_digit(*at); at++, length++)
                number = 10 * number + (*at - '0');
            if (*at == ':') {
                parts[PART_HOUR] = number;
                at++;
                if (!read_digits(&at, 2, &parts[PART_MINUTE]))
                    return false;
                if (*at == ':') {
                    at++;
                    if (!read_digits(&at, 2, &parts[PART_SECOND]))
                        return false;
                }
            } else if (*at == '/' && numbers == 0 && !has_month) {
                parts[PART_MONTH] = number - 1;
                has_month = true;
                at++;
            } else if (length >= 3 || numbers > 0) {
                parts[PART_YEAR] = number + (length < 3 ? number < 50 ? 2000 : 1900 : 0);
                has_year = true;
            } else {
                parts[PART_DAY] = number;
                numbers++;
            }
        } else if (*at == '(') {
            break; /* the name of the time zone */
        } else if ((*at == '+' || *at == '-') && is_digit(at[1]) && has_year) {
            if (!read_zone(&at, zone))
                return false;
        } else {
            at++;
        }
    }
    return has_month && has_year && parts[PART_MONTH] >= 0 && parts[PART_MONTH] < 12 &&
           parts[PART_DAY] >= 1 && parts[PART_DAY] <= 31;
}

static double read_time(js_value value)
{
    size_t length;
    const char *text = js_to_text(value, &length);
    double parts[PARTS] = { 0 }, zone = 0;
    while (*text == ' ')
        text++;
    if (!read_iso(text, parts, &zone)) {
        memset(parts, 0, sizeof(parts));
        parts[PART_DAY] = 1;
        zone = 0;
        if (!read_free(text, parts, &zone))
            return NAN;
    }
    if (parts[PART_HOUR] > 24 || parts[PART_MINUTE] > 59 || parts[PART_SECOND] > 59)
        return NAN;
    return make_time(parts) - zone * 60000;
}

/* --- Writing texts ---------------------------------------------------------------------------- */

enum { WRITE_ALL, WRITE_DATE, WRITE_TIME, WRITE_UTC, WRITE_ISO, WRITE_JSON, WRITE_LOCAL,
       WRITE_LOCAL_DATE, WRITE_LOCAL_TIME };

static js_value write_time(double time, int form)
{
    int parts[PARTS];
    char text[100];
    if (time != time) {
        if (form == WRITE_ISO)
            js_throw(JS_RANGE_ERROR, "the date is not valid");
        return form == WRITE_JSON ? JS_NULL : js_word("Invalid Date");
    }
    split_time(time, parts);
    int year = parts[PART_YEAR], month = parts[PART_MONTH], day = parts[PART_DAY];
    int hour = parts[PART_HOUR], minute = parts[PART_MINUTE], second = parts[PART_SECOND];
    const char *day_name = day_names[parts[PART_WEEKDAY]], *month_name = month_names[month];
    char date[48], clock[24];
    snprintf(date, sizeof(date), "%c%c%c %c%c%c %02d %s%04d", day_name[0], day_name[1],
             day_name[2], month_name[0], month_name[1], month_name[2], day, year < 0 ? "-" : "",
             year < 0 ? -year : year);
    snprintf(clock, sizeof(clock), "%02d:%02d:%02d", hour, minute, second);
    switch (form) {
    case WRITE_ALL:
        snprintf(text, sizeof(text), "%s %s GMT+0000 (UTC)", date, clock);
        break;
    case WRITE_DATE:
        return js_word(date);
    case WRITE_TIME:
        snprintf(text, sizeof(text), "%s GMT+0000 (UTC)", clock);
        break;
    case WRITE_UTC:
        snprintf(text, sizeof(text), "%c%c%c, %02d %c%c%c %04d %s GMT", day_name[0], day_name[1],
                 day_name[2], day, month_name[0], month_name[1], month_name[2], year, clock);
        break;
    case WRITE_ISO:
    case WRITE_JSON:
        if (year >= 0 && year <= 9999)
            snprintf(text, sizeof(text), "%04d-%02d-%02dT%s.%03dZ", year, month + 1, day, clock,
                     parts[PART_MILLISECOND]);
        else
            snprintf(text, sizeof(text), "%c%06d-%02d-%02dT%s.%03dZ", year < 0 ? '-' : '+',
                     year < 0 ? -year : year, month + 1, day, clock, parts[PART_MILLISECOND]);
        break;
    default: {
        char local_date[24], local_clock[24];
        snprintf(local_date, sizeof(local_date), "%d/%d/%d", month + 1, day, year);
        snprintf(local_clock, sizeof(local_clock), "%d:%02d:%02d %s",
                 hour % 12 ? hour % 12 : 12, minute, second, hour < 12 ? "AM" : "PM");
        if (form == WRITE_LOCAL_DATE)
            return js_word(local_date);
        if (form == WRITE_LOCAL_TIME)
            return js_word(local_clock);
        snprintf(text, sizeof(text), "%s, %s", local_date, local_clock);
    }
    }
    return js_word(text);
}

/* --- What scripts see ------------------------------------------------------------------------- */

static struct js_object *need_date(js_value self)
{
    if (!js_is_class(self, CLASS_DATE))
        js_throw(JS_TYPE_ERROR, "this is no date");
    return js_as_object(self);
}

/* A time from separate numbers, starting with the year. */
static double from_arguments(const js_value *arguments, int count)
{
    double parts[PARTS] = { [PART_DAY] = 1 };
    for (int i = 0; i < count && i <= PART_MILLISECOND; i++) {
        double number = js_to_number(arguments[i]);
        parts[i] = number != number ? number : js_to_integer(js_number(number));
    }
    if (parts[PART_YEAR] >= 0 && parts[PART_YEAR] <= 99)
        parts[PART_YEAR] += 1900;
    return make_time(parts);
}

JS_FUNCTION(date_new)
{
    if (js.new_target == JS_UNDEFINED)
        return write_time(now(), WRITE_ALL);
    struct js_object *date = js_make(CLASS_DATE, js.object_prototype);
    date->time = NAN;
    if (count == 0) {
        date->time = now();
    } else if (count == 1) {
        js_value value = js_is_class(arguments[0], CLASS_DATE)
                             ? js_number(js_as_object(arguments[0])->time)
                             : js_to_primitive(arguments[0], false);
        double time = js_is(value, JS_STRING) ? read_time(value) : js_to_number(value);
        if (fabs(time) <= MAX_TIME)
            date->time = js_to_integer(js_number(time));
    } else {
        date->time = from_arguments(arguments, count);
    }
    return js_from_object(date);
}

JS_FUNCTION(date_now)
{
    return js_number(now());
}

JS_FUNCTION(date_parse)
{
    return js_number(read_time(arguments[0]));
}

JS_FUNCTION(date_utc)
{
    return js_number(from_arguments(arguments, count));
}

JS_FUNCTION(date_get)
{
    double time = need_date(self)->time;
    int parts[PARTS];
    if (time != time)
        return js_number(NAN);
    split_time(time, parts);
    return js_number(parts[option]);
}

/* The arguments are `option` and the parts after it. */
JS_FUNCTION(date_set)
{
    struct js_object *date = need_date(self);
    int old[PARTS];
    double parts[PARTS];
    bool is_valid = date->time == date->time;
    int last = option <= PART_DAY ? PART_DAY : PART_MILLISECOND;
    split_time(is_valid ? date->time : 0, old);
    for (int i = 0; i <= PART_MILLISECOND; i++)
        parts[i] = old[i];
    for (int i = 0; i < (count > 0 ? count : 1) && option + i <= last; i++) {
        double number = js_to_number(arguments[i]);
        parts[option + i] = number != number ? number : js_to_integer(js_number(number));
    }
    if (is_valid || option == PART_YEAR)
        date->time = make_time(parts);
    return js_number(date->time);
}

JS_FUNCTION(date_get_time)
{
    return js_number(need_date(self)->time);
}

JS_FUNCTION(date_set_time)
{
    double time = js_to_number(arguments[0]);
    need_date(self)->time = fabs(time) <= MAX_TIME ? js_to_integer(js_number(time)) : NAN;
    return js_number(js_as_object(self)->time);
}

JS_FUNCTION(date_zone)
{
    need_date(self);
    return js_number(0);
}

JS_FUNCTION(date_get_old_year)
{
    js_value year = date_get(self, arguments, count, PART_YEAR);
    return js_number(js_as_number(year) - 1900);
}

/* The name of a month or day, if the options ask for one. Returns how it is wanted: 0 for not at
 * all, 1 for a number, 2 for a number with two digits, 3 for a short name or 4 for all of it. */
static int wanted_form(js_value options, const char *name)
{
    size_t length;
    js_value value = js_get(options, name);
    if (value == JS_UNDEFINED)
        return 0;
    const char *text = js_to_text(value, &length);
    return strcmp(text, "long") == 0 ? 4 : strcmp(text, "short") == 0 ||
           strcmp(text, "narrow") == 0 ? 3 : strcmp(text, "2-digit") == 0 ? 2 : 1;
}

static void put_name(struct js_builder *builder, const char *name, int form)
{
    for (int i = 0; name[i] && (form == 4 || i < 3); i++)
        js_put_unit(builder, (uint8_t)name[i]);
}

static void put_number(struct js_builder *builder, int number, int form)
{
    char text[16];
    snprintf(text, sizeof(text), form == 2 ? "%02d" : "%d", form == 2 ? number % 100 : number);
    js_put_text(builder, text);
}

/* As in English, and with the parts that the second argument asks for. */
static js_value write_with_options(double time, js_value options, int form)
{
    int parts[PARTS];
    struct js_builder builder = { 0 };
    int weekday = wanted_form(options, "weekday"), year = wanted_form(options, "year");
    int month = wanted_form(options, "month"), day = wanted_form(options, "day");
    int hour = wanted_form(options, "hour"), minute = wanted_form(options, "minute");
    int second = wanted_form(options, "second");
    bool has_date = weekday || year || month || day, has_time = hour || minute || second;
    if (time != time || (!has_date && !has_time))
        return write_time(time, form);
    if (form == WRITE_LOCAL_DATE && !has_date)
        year = month = day = has_date = 1;
    if (form == WRITE_LOCAL_TIME && !has_time)
        hour = minute = second = has_time = 1;
    bool has_twelve = js_get(options, "hour12") != JS_FALSE;
    split_time(time, parts);
    if (weekday) {
        put_name(&builder, day_names[parts[PART_WEEKDAY]], weekday);
        js_put_text(&builder, year || month || day ? ", " : "");
    }
    if (month >= 3) {
        put_name(&builder, month_names[parts[PART_MONTH]], month);
        js_put_text(&builder, day ? " " : year ? " " : "");
        if (day)
            put_number(&builder, parts[PART_DAY], day);
        js_put_text(&builder, day && year ? ", " : "");
    } else {
        if (month)
            put_number(&builder, parts[PART_MONTH] + 1, month);
        js_put_text(&builder, month && day ? "/" : "");
        if (day)
            put_number(&builder, parts[PART_DAY], day);
        js_put_text(&builder, (month || day) && year ? "/" : "");
    }
    if (year)
        put_number(&builder, parts[PART_YEAR], year);
    js_put_text(&builder, has_date && has_time ? ", " : "");
    if (hour) {
        int value = parts[PART_HOUR];
        put_number(&builder, has_twelve ? (value % 12 ? value % 12 : 12) : value,
                   has_twelve ? hour : 2);
        js_put_text(&builder, minute || second ? ":" : "");
    }
    if (minute)
        put_number(&builder, parts[PART_MINUTE], hour ? 2 : minute);
    js_put_text(&builder, minute && second ? ":" : "");
    if (second)
        put_number(&builder, parts[PART_SECOND], minute ? 2 : second);
    if (hour && has_twelve)
        js_put_text(&builder, parts[PART_HOUR] < 12 ? " AM" : " PM");
    return js_from_string(js_builder_finish(&builder));
}

/* `option` is the form. */
JS_FUNCTION(date_write)
{
    double time = need_date(self)->time;
    if (option >= WRITE_LOCAL && js_is(arguments[1], JS_OBJECT))
        return write_with_options(time, arguments[1], option);
    return write_time(time, option);
}

JS_FUNCTION(date_to_primitive)
{
    size_t length;
    js_value hint = js_is(arguments[0], JS_STRING) ? arguments[0] : js_word("default");
    bool is_number = strcmp(js_to_text(hint, &length), "number") == 0;
    return is_number ? js_number(need_date(self)->time) : write_time(need_date(self)->time,
                                                                     WRITE_ALL);
}

void js_add_dates(void)
{
    static const struct js_member functions[] = {
        { "now", date_now, 0 },
        { "parse", date_parse, 1 },
        { "UTC", date_utc, 7 },
    };
    static const struct js_member members[] = {
        { "getTime", date_get_time, 0 },
        { "valueOf", date_get_time, 0 },
        { "setTime", date_set_time, 1 },
        { "getTimezoneOffset", date_zone, 0 },
        { "getYear", date_get_old_year, 0 },
        { "toString", date_write, 0, WRITE_ALL },
        { "toDateString", date_write, 0, WRITE_DATE },
        { "toTimeString", date_write, 0, WRITE_TIME },
        { "toUTCString", date_write, 0, WRITE_UTC },
        { "toGMTString", date_write, 0, WRITE_UTC },
        { "toISOString", date_write, 0, WRITE_ISO },
        { "toJSON", date_write, 0, WRITE_JSON },
        { "toLocaleString", date_write, 2, WRITE_LOCAL },
        { "toLocaleDateString", date_write, 2, WRITE_LOCAL_DATE },
        { "toLocaleTimeString", date_write, 2, WRITE_LOCAL_TIME },
        { "@@toPrimitive", date_to_primitive, 1 },
    };
    static const char *const part_names[PARTS] = { "FullYear", "Month", "Date", "Hours", "Minutes",
                                                   "Seconds", "Milliseconds", "Day" };
    struct js_object *prototype = js_object_new(CLASS_OBJECT, js.object_prototype);
    struct js_object *constructor = js_add_class_for("Date", date_new, 7, prototype);
    JS_ADD_MEMBERS(js_from_object(constructor), functions);
    JS_ADD_MEMBERS(js_from_object(prototype), members);
    for (int i = 0; i < PARTS; i++) {
        for (int is_utc = 0; is_utc < 2; is_utc++) {
            char name[32];
            snprintf(name, sizeof(name), "get%s%s", is_utc ? "UTC" : "", part_names[i]);
            js_put_word(prototype, name, js_new_function(name, date_get, 0, i), PROPERTY_HIDDEN);
            name[0] = 's';
            if (i != PART_WEEKDAY)
                js_put_word(prototype, name, js_new_function(name, date_set, 1, i),
                            PROPERTY_HIDDEN);
        }
    }
}
