#include <picture_file.h>

#include "image.h"

static const uint8_t signature[] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };

const char *paint_read(const char *path, struct image *image, struct file_status *status,
                       bool *is_opaque_png)
{
    int error = stat(path, status);
    if (error)
        return error_text(error);
    if (status->type != INODE_FILE)
        return "Choose a regular file.";
    if (status->size == 0 || status->size > (16 << 20))
        return "Choose a picture file between 1 byte and 16 MiB.";

    size_t length = (size_t)status->size;
    uint8_t *data = memory_get(length, false);
    if (!data)
        return error_text(ENOMEM);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        free(data);
        return error_text(fd);
    }
    size_t received = 0;
    while (received < length) {
        int64_t count = read(fd, data + received, length - received);
        if (count <= 0) {
            error = count < 0 ? (int)count : -EIO;
            break;
        }
        received += (size_t)count;
    }
    close(fd);
    struct file_status current;
    if (!error && (stat(path, &current) || status->id != current.id ||
                   status->version != current.version))
        error = -EBUSY;

    struct sink sink = { 0 };
    const char *problem = error ? error_text(error)
                                : picture_decode(data, length, 0, 0, false, &sink);
    *is_opaque_png = length >= sizeof(signature) && !problem && sink.picture.is_opaque &&
                     memcmp(data, signature, sizeof(signature)) == 0;
    free(data);
    if (problem)
        return problem;

    int width = sink.picture.stored_width, height = sink.picture.stored_height;
    if (!sink.pixels || width <= 0 || height <= 0 || width > PAINT_MAX_SIDE ||
        height > PAINT_MAX_SIDE || width * height > PAINT_MAX_PIXELS ||
        sink.picture.factor != 1) {
        free(sink.pixels);
        return "Pictures can have up to 2048 pixels on each side and 1,048,576 pixels in total.";
    }
    for (int i = 0; i < width * height; i++) {
        uint32_t pixel = sink.pixels[i];
        uint32_t white = 255 - (pixel >> 24);
        sink.pixels[i] = (pixel & 0xFFFFFF) + white * 0x010101;
    }
    *image = (struct image){ width, height, sink.pixels };
    return NULL;
}

static void big_endian(uint8_t bytes[4], uint32_t number)
{
    for (int i = 0; i < 4; i++)
        bytes[i] = (uint8_t)(number >> (24 - i * 8));
}

static uint32_t crc_bytes(uint32_t crc, const uint8_t *bytes, size_t length)
{
    /* CRC-32, four bits at a time. */
    static const uint32_t table[] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC,
        0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
        0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
    };
    for (size_t i = 0; i < length; i++) {
        crc ^= bytes[i];
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return crc;
}

static int chunk(int fd, const char type[4], const uint8_t *data, size_t length)
{
    uint8_t header[8], checksum[4];
    big_endian(header, (uint32_t)length);
    memcpy(header + 4, type, 4);
    uint32_t crc = crc_bytes(UINT32_MAX, header + 4, 4);
    big_endian(checksum, ~crc_bytes(crc, data, length));
    int error = write_all(fd, header, sizeof(header));
    if (!error && length)
        error = write_all(fd, data, length);
    return error ? error : write_all(fd, checksum, sizeof(checksum));
}

static int write_png(int fd, const struct image *image)
{
    uint8_t header[13] = { [8] = 8, [9] = 2 }; /* 8-bit RGB */
    big_endian(header, (uint32_t)image->width);
    big_endian(header + 4, (uint32_t)image->height);
    int error = write_all(fd, signature, sizeof(signature));
    if (!error)
        error = chunk(fd, "IHDR", header, sizeof(header));

    /* One uncompressed deflate block per row, together forming a single zlib stream. */
    uint8_t block[2 + 5 + 1 + 3 * PAINT_MAX_SIDE + 4];
    unsigned a = 1, b = 0;
    unsigned length = 1 + 3 * (unsigned)image->width;
    const uint32_t *pixel = image->pixels;
    for (int y = 0; !error && y < image->height; y++) {
        bool last = y == image->height - 1;
        uint8_t *out = block;
        if (!y) {
            *out++ = 0x78;
            *out++ = 0x01;
        }
        *out++ = last;
        *out++ = (uint8_t)length;
        *out++ = (uint8_t)(length >> 8);
        *out++ = (uint8_t)~length;
        *out++ = (uint8_t)(~length >> 8);
        uint8_t *row = out;
        *out++ = 0; /* no PNG row filter */
        for (int x = 0; x < image->width; x++, pixel++) {
            *out++ = (uint8_t)(*pixel >> 16);
            *out++ = (uint8_t)(*pixel >> 8);
            *out++ = (uint8_t)*pixel;
        }
        for (; row < out; row++) {
            a = (a + *row) % 65521;
            b = (b + a) % 65521;
        }
        if (last) {
            big_endian(out, b << 16 | a);
            out += 4;
        }
        error = chunk(fd, "IDAT", block, (size_t)(out - block));
    }
    return error ? error : chunk(fd, "IEND", NULL, 0);
}

/* Write in the destination directory, then replace the old file once the image is complete.
 * Each process has its own temporary names. Check the target again before replacing it. */
int paint_write(const char *path, const struct image *image, const struct file_status *expected)
{
    char temporary[PATH_MAX];
    int directory = (int)(base_name(path) - path);
    int error = -EEXIST;
    for (int attempt = 0; attempt < 100; attempt++) {
        if (snprintf(temporary, sizeof(temporary), "%.*s.paint-%d-%d", directory, path,
                     getpid(), attempt) >= PATH_MAX)
            return -ENAMETOOLONG;
        struct file_status status;
        error = stat(temporary, &status);
        if (error)
            break;
    }
    if (error != -ENOENT)
        return error ? error : -EEXIST;
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return fd;
    error = write_png(fd, image);
    int close_error = close(fd);
    if (!error)
        error = close_error;
    if (!error) {
        struct file_status current;
        int found = stat(path, &current);
        if (found == -ENOENT)
            error = expected->id ? -EBUSY : 0;
        else if (found)
            error = found;
        else if (expected->id != current.id || expected->version != current.version)
            error = -EBUSY;
    }
    if (!error)
        error = rename(temporary, path);
    if (error)
        remove(temporary);
    return error;
}
