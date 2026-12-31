#include "browser.h"

/* Working with parts of texts. */

char to_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}

bool is_blank(char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

bool is_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

int hex_value(char c)
{
    c = to_lower(c);
    return is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool text_is(struct text text, const char *word)
{
    size_t i = 0;
    while (i < text.length && word[i] && to_lower(text.start[i]) == word[i])
        i++;
    return i == text.length && !word[i];
}

bool text_contains(struct text text, const char *word)
{
    size_t length = strlen(word);
    for (; text.length >= length; text.start++, text.length--) {
        if (text_is((struct text){ text.start, length }, word))
            return true;
    }
    return false;
}

struct text text_trim(struct text text)
{
    while (text.length > 0 && is_blank(text.start[0]))
        text.start++, text.length--;
    while (text.length > 0 && is_blank(text.start[text.length - 1]))
        text.length--;
    return text;
}

struct text text_next(struct text *rest, char separator)
{
    while (rest->length > 0 && (is_blank(rest->start[0]) || rest->start[0] == separator))
        rest->start++, rest->length--;
    struct text word = { rest->start, 0 };
    while (rest->length > 0 && !is_blank(rest->start[0]) && rest->start[0] != separator)
        rest->start++, rest->length--, word.length++;
    return word;
}

int parse_int(const char *text, int other)
{
    while (is_blank(*text))
        text++;
    bool is_negative = *text == '-';
    if (*text == '-' || *text == '+')
        text++;
    if (!is_digit(*text))
        return other;
    int number = 0;
    for (; is_digit(*text) && number < 10000000; text++)
        number = number * 10 + *text - '0';
    return is_negative ? -number : number;
}

size_t utf8_put(char *text, uint32_t character)
{
    if (character < 0x80) {
        text[0] = (char)character;
        return 1;
    }
    size_t length = character < 0x800 ? 2 : character < 0x10000 ? 3 : 4;
    for (size_t i = length; i-- > 1; character >>= 6)
        text[i] = (char)(0x80 | (character & 0x3F));
    static const uint8_t first[] = { 0, 0, 0xC0, 0xE0, 0xF0 };
    text[0] = (char)(first[length] | character);
    return length;
}
