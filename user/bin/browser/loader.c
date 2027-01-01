#include "browser.h"

/* Getting files, which another process does, so that the window does not stand still. */

#define MAX_FILE (8u << 20)

static void start(struct transfer *transfer, const char *address, const char *form,
                  const char *page, struct order order)
{
    int input[2], output[2];
    *transfer = (struct transfer){ .fd = -1 };
    snprintf(transfer->address, sizeof(transfer->address), "%s", address);
    int error = pipe(input);
    if (!error) {
        error = pipe(output);
        if (error) {
            close(input[0]);
            close(input[1]);
        }
    }
    if (error) {
        snprintf(transfer->problem, sizeof(transfer->problem), "%s", error_text(error));
        transfer->is_done = true;
        return;
    }
    char *const arguments[] = { "browser", "--fetch", NULL };
    transfer->process = spawn_in_group("/bin/browser", arguments,
                                       (const int[]){ input[0], output[1], STDERR }, GROUP_NEW);
    close(input[0]);
    close(output[1]);
    transfer->fd = output[0];
    if (transfer->process < 0) {
        snprintf(transfer->problem, sizeof(transfer->problem), "%s",
                 error_text(transfer->process));
        close(transfer->fd);
        transfer->fd = -1;
        transfer->is_done = true;
    } else {
        size_t length = 0;
        bool is_web = url_has_scheme(address, "http") || url_has_scheme(address, "https");
        if (is_web)
            cookies_update();
        char *cookies = is_web ? cookies_write(&length) : NULL;
        order.address_length = (uint32_t)strlen(address);
        order.page_length = (uint32_t)strlen(page);
        order.cookies_length = (uint32_t)length;
        /* If this fails, the process does not answer, which is noticed later. */
        if (write_all(input[1], &order, sizeof(order)) == 0 &&
            write_all(input[1], address, order.address_length) == 0 &&
            write_all(input[1], page, order.page_length) == 0 &&
            (!cookies || write_all(input[1], cookies, length) == 0) && form)
            write_all(input[1], form, order.form_length);
        free(cookies);
    }
    close(input[1]);
}

void transfer_start(struct transfer *transfer, const char *address, const char *form,
                    size_t form_length, const char *page)
{
    start(transfer, address, form, page ? page : "",
          (struct order){ .form_length = (uint32_t)form_length, .has_form = form });
}

void transfer_start_sheet(struct transfer *transfer, const char *address, const char *page)
{
    start(transfer, address, NULL, page, (struct order){ .is_part = true });
}

void transfer_start_picture(struct transfer *transfer, const char *address, int width, int height,
                            const char *page)
{
    start(transfer, address, NULL, page, (struct order){ .is_part = true, .is_picture = true,
                                                         .width = width, .height = height });
}

static void finish(struct transfer *transfer, const char *problem)
{
    if (problem)
        snprintf(transfer->problem, sizeof(transfer->problem), "%s", problem);
    if (transfer->fd >= 0)
        close(transfer->fd);
    transfer->fd = -1;
    transfer->is_done = true;
    free(transfer->cookie);
    transfer->cookie = NULL;
    cookies_save();
}

/* Keep a part of the file. Returns false if that is not possible. */
static bool keep(struct transfer *transfer, const char *data, size_t length)
{
    if (transfer->length + length > transfer->room) {
        size_t room = transfer->room ? transfer->room * 2 : 0x10000;
        while (room < transfer->length + length)
            room *= 2;
        char *larger = malloc(room);
        if (!larger)
            return false;
        if (transfer->data)
            memcpy(larger, transfer->data, transfer->length);
        free(transfer->data);
        transfer->data = larger;
        transfer->room = room;
    }
    memcpy(transfer->data + transfer->length, data, length);
    transfer->length += length;
    return true;
}

/* Add to a text that arrives in pieces. */
static void add_text(char *text, size_t size, size_t position, const char *data, size_t length)
{
    if (position >= size - 1)
        return;
    if (length > size - 1 - position)
        length = size - 1 - position;
    memcpy(text + position, data, length);
    text[position + length] = '\0';
}

/* The size of a picture has arrived. All of it needs the memory at once. */
static void prepare_picture(struct transfer *transfer)
{
    const struct decoded *picture = &transfer->picture;
    size_t size = (size_t)picture->stored_width * (size_t)picture->stored_height *
                  sizeof(uint32_t) + picture->changes_size;
    transfer->data = memory_get(size, true);
    transfer->room = size;
    if (!transfer->data) {
        transfer->lacks_memory = true;
        finish(transfer, "There is not enough memory for the picture.");
    }
}

static void take_cookie(struct transfer *transfer, size_t position, const char *data, size_t length)
{
    if (position == 0 && length > 0) {
        free(transfer->cookie);
        transfer->cookie = transfer->part.length < 0x10000 ? malloc(transfer->part.length + 1ul)
                                                           : NULL;
    }
    if (!transfer->cookie)
        return;
    memcpy(transfer->cookie + position, data, length);
    if (position + length < transfer->part.length)
        return;
    transfer->cookie[transfer->part.length] = '\0';
    cookies_take(transfer->cookie);
    free(transfer->cookie);
    transfer->cookie = NULL;
}

/* Use what has arrived of the content of a part. */
static void use(struct transfer *transfer, const char *data, size_t length)
{
    size_t position = transfer->part_read - sizeof(transfer->part);
    switch (transfer->part.type) {
    case PART_ADDRESS:
        add_text(transfer->address, sizeof(transfer->address), position, data, length);
        break;
    case PART_TYPE:
        add_text(transfer->type, sizeof(transfer->type), position, data, length);
        break;
    case PART_STATUS:
        for (size_t i = 0; i < length; i++)
            transfer->status = transfer->status * 10 + (uint32_t)(data[i] - '0');
        break;
    case PART_COOKIE:
        take_cookie(transfer, position, data, length);
        break;
    case PART_PICTURE:
        if (transfer->part.length != sizeof(transfer->picture))
            break;
        memcpy((char *)&transfer->picture + position, data, length);
        if (position + length == sizeof(transfer->picture))
            prepare_picture(transfer);
        break;
    case PART_DATA:
        if (transfer->length + length > (transfer->picture.width ? transfer->room : MAX_FILE))
            finish(transfer, "The file is too large for the browser.");
        else if (!keep(transfer, data, length))
            finish(transfer, "There is not enough memory for the file.");
        break;
    case PART_PROBLEM:
    case PART_NO_MEMORY:
        add_text(transfer->problem, sizeof(transfer->problem), position, data, length);
        break;
    default:
        break;
    }
}

void transfer_read(struct transfer *transfer)
{
    static char buffer[0x4000];
    int64_t count = read(transfer->fd, buffer, sizeof(buffer));
    if (count <= 0) {
        finish(transfer, "The process that gets files has ended too early.");
        return;
    }
    const char *data = buffer;
    size_t left = (size_t)count;
    const size_t header = sizeof(transfer->part);
    while (!transfer->is_done) {
        if (transfer->part_read < header) {
            size_t length = header - transfer->part_read;
            length = length < left ? length : left;
            memcpy((char *)&transfer->part + transfer->part_read, data, length);
            transfer->part_read += length;
            data += length;
            left -= length;
            if (transfer->part_read < header)
                return;
        }
        size_t length = transfer->part.length - (transfer->part_read - header);
        length = length < left ? length : left;
        use(transfer, data, length);
        transfer->part_read += length;
        data += length;
        left -= length;
        if (transfer->part_read - header < transfer->part.length)
            return;
        transfer->part_read = 0;
        transfer->lacks_memory |= transfer->part.type == PART_NO_MEMORY;
        if (transfer->part.type == PART_END || transfer->part.type == PART_PROBLEM ||
            transfer->part.type == PART_NO_MEMORY)
            finish(transfer, NULL);
    }
}

void transfer_stop(struct transfer *transfer)
{
    if (!transfer->is_done && transfer->fd >= 0)
        kill_process(transfer->process);
    finish(transfer, NULL);
}

void transfer_clear(struct transfer *transfer)
{
    transfer_stop(transfer);
    free(transfer->data);
    *transfer = (struct transfer){ .fd = -1, .is_done = true };
}
