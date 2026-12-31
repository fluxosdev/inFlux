#include "crypto.h"

bool der_is_next(const struct span *input, unsigned tag)
{
    return input->size > 0 && input->data[0] == tag;
}

bool der_take_whole(struct span *input, unsigned tag, struct span *content, struct span *whole)
{
    if (!der_is_next(input, tag) || input->size < 2)
        return false;
    size_t size = input->data[1], start = 2;
    if (size >= 0x80) { /* how many bytes the size itself has */
        size_t count = size - 0x80;
        if (count == 0 || count > 4 || count > input->size - 2)
            return false;
        for (size = 0; start < 2 + count; start++)
            size = size << 8 | input->data[start];
        /* There is only one right way to write it. */
        if (size < 0x80 || size >> 8 * (count - 1) == 0)
            return false;
    }
    if (size > input->size - start)
        return false;
    *content = (struct span){ input->data + start, size };
    if (whole)
        *whole = (struct span){ input->data, start + size };
    input->data += start + size;
    input->size -= start + size;
    return true;
}

bool der_take(struct span *input, unsigned tag, struct span *content)
{
    return der_take_whole(input, tag, content, NULL);
}

bool der_take_integer(struct span *input, struct span *number)
{
    if (!der_take(input, DER_INTEGER, number) || number->size == 0 || number->data[0] & 0x80)
        return false;
    if (number->data[0] == 0 && number->size > 1) {
        if (!(number->data[1] & 0x80)) /* only then there is a zero */
            return false;
        number->data++;
        number->size--;
    }
    return true;
}

bool der_take_bits(struct span *input, struct span *bits)
{
    /* The first byte is the number of unused bits at the end. */
    if (!der_take(input, DER_BIT_STRING, bits) || bits->size == 0 || bits->data[0] != 0)
        return false;
    bits->data++;
    bits->size--;
    return true;
}
