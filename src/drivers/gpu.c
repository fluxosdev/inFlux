#include "drivers/gpu.h"

#include <stddef.h>

#include "abi/display.h"
#include "abi/errno.h"
#include "drivers/screen.h"
#include "fs/vfs.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/usercopy.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

struct image {
    struct inode inode; /* must be first */
    struct gpu_context *context;
    unsigned width, height; /* 0 until there is one */
};

static struct gpu_card *card;

/* --- Taking turns ---------------------------------------------------------- */

/* Only one process at a time can use the driver. A mutex would not be fair: a program that draws
 * all the time would have it again before another one that waits for it has woken up. So everyone
 * gets a number, and is served in that order. */
static struct spinlock turn_lock; /* protects all of this */
static struct wait_queue turn_waiters;
static uint64_t next_number, served_number;

static void take_turn(void)
{
    uint64_t flags = spin_lock(&turn_lock);
    uint64_t number = next_number++;
    while (served_number != number)
        wait_queue_sleep(&turn_waiters, &turn_lock);
    spin_unlock(&turn_lock, flags);
}

static void end_turn(void)
{
    uint64_t flags = spin_lock(&turn_lock);
    served_number++;
    wait_queue_wake_all(&turn_waiters);
    spin_unlock(&turn_lock, flags);
}

/* --- The file -------------------------------------------------------------- */

static void image_release(struct inode *inode)
{
    struct image *image = (struct image *)inode;
    take_turn();
    if (image->context)
        card->operations->close(image->context);
    end_turn();
    kfree(image);
}

/* Drawing takes more than bytes, so there are own system calls for it. */
static int64_t image_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    (void)inode, (void)buffer, (void)count, (void)offset;
    return -EINVAL;
}

static const struct inode_operations operations = {
    .read = image_read,
    .release = image_release,
};

int gpu_open(struct gpu_info *info, struct file **result)
{
    if (!card)
        return -ENODEV;
    struct image *image = kmalloc(sizeof(*image));
    if (!image)
        return -ENOMEM;
    *image = (struct image){ .inode = { &operations, INODE_DEVICE, 1 } };

    memset(info, 0, sizeof(*info));
    take_turn();
    int error = card->operations->open(card, &image->context);
    if (!error)
        card->operations->describe(card, info);
    end_turn();
    if (error) {
        kfree(image);
        return error;
    }
    return vfs_open_inode(&image->inode, O_RDONLY, result); /* if this fails, it releases it */
}

bool gpu_is(const struct file *file)
{
    return file->inode->operations == &operations;
}

/* --- What to do with it ---------------------------------------------------- */

int gpu_resize(struct file *file, uint64_t width, uint64_t height)
{
    struct image *image = (struct image *)file->inode;
    if (width < 1 || width > GPU_MAX_SIZE || height < 1 || height > GPU_MAX_SIZE)
        return -EINVAL;
    take_turn();
    int error = card->operations->resize(image->context, (unsigned)width, (unsigned)height);
    image->width = error ? 0 : (unsigned)width;
    image->height = error ? 0 : (unsigned)height;
    end_turn();
    return error;
}

static bool is_texture_size(uint32_t size)
{
    return size >= 1 && size <= GPU_MAX_TEXTURE_SIZE && (size & (size - 1)) == 0;
}

static bool is_picture_size(uint32_t size)
{
    return size >= 1 && size <= GPU_MAX_PICTURE_SIZE;
}

static bool is_texture_valid(const struct gpu_texture *texture)
{
    if (texture->level_count == 1)
        return is_picture_size(texture->width) && is_picture_size(texture->height);
    if (!is_texture_size(texture->width) || !is_texture_size(texture->height))
        return false;
    uint32_t largest = texture->width > texture->height ? texture->width : texture->height;
    /* There can be levels until both sizes are 1. */
    return texture->level_count >= 1 && texture->level_count <= GPU_MAX_LEVELS &&
           largest >> (texture->level_count - 1) != 0;
}

int gpu_set_texture(struct file *file, uint64_t number, uint64_t user_texture)
{
    struct image *image = (struct image *)file->inode;
    struct gpu_texture texture;
    if (number >= GPU_MAX_TEXTURES)
        return -EINVAL;
    if (user_texture) {
        if (!copy_from_user(&texture, user_texture, sizeof(texture)))
            return -EFAULT;
        if (!is_texture_valid(&texture))
            return -EINVAL;
    }
    take_turn();
    int error = card->operations->set_texture(image->context, (unsigned)number,
                                              user_texture ? &texture : NULL);
    end_turn();
    return error;
}

int gpu_update_texture(struct file *file, uint64_t number, uint64_t user_update)
{
    struct image *image = (struct image *)file->inode;
    struct gpu_update update;
    if (!copy_from_user(&update, user_update, sizeof(update)))
        return -EFAULT;
    /* The driver knows the size of the texture. These limits keep the addresses from overflowing. */
    if (number >= GPU_MAX_TEXTURES || !is_picture_size(update.width) ||
        !is_picture_size(update.height) || update.x > GPU_MAX_PICTURE_SIZE ||
        update.y > GPU_MAX_PICTURE_SIZE || update.row > UINT32_MAX)
        return -EINVAL;
    take_turn();
    int error = card->operations->update_texture(image->context, (unsigned)number, &update);
    end_turn();
    return error;
}

static bool is_draw_valid(const struct image *image, const struct gpu_draw *draw,
                          uint64_t vertex_count)
{
    if (draw->count % 3 != 0 || draw->first > vertex_count ||
        draw->count > vertex_count - draw->first)
        return false;
    if (draw->scissor_x > image->width || draw->scissor_width > image->width - draw->scissor_x ||
        draw->scissor_y > image->height || draw->scissor_height > image->height - draw->scissor_y)
        return false;
    if (draw->texture < -1 || draw->texture >= GPU_MAX_TEXTURES)
        return false;
    return draw->min_filter < GPU_FILTERS && draw->mag_filter <= GPU_LINEAR &&
           draw->wrap_s < GPU_WRAPS && draw->wrap_t < GPU_WRAPS &&
           draw->combine_colour < GPU_COMBINATIONS && draw->combine_alpha < GPU_DECAL &&
           draw->alpha_test < GPU_COMPARISONS && draw->depth_test < GPU_COMPARISONS &&
           draw->source_factor < GPU_FACTORS && draw->target_factor < GPU_FACTORS &&
           draw->colour_mask <= 0xF;
}

int gpu_draw(struct file *file, uint64_t user_draws, uint64_t draw_count, uint64_t user_vertices,
             uint64_t vertex_count)
{
    struct image *image = (struct image *)file->inode;
    if (draw_count > GPU_MAX_DRAWS || vertex_count > GPU_MAX_VERTICES)
        return -EINVAL;
    if (draw_count == 0)
        return 0;
    /* This has to be a copy, as the program could change it after it has been checked. */
    struct gpu_draw *draws = kmalloc(draw_count * sizeof(*draws));
    if (!draws)
        return -ENOMEM;
    int error = copy_from_user(draws, user_draws, draw_count * sizeof(*draws)) ? 0 : -EFAULT;

    take_turn();
    if (!error && image->width == 0)
        error = -EINVAL;
    for (uint64_t i = 0; i < draw_count && !error; i++)
        error = is_draw_valid(image, &draws[i], vertex_count) ? 0 : -EINVAL;
    if (!error)
        error = card->operations->draw(image->context, draws, (unsigned)draw_count, user_vertices,
                                       (unsigned)vertex_count);
    end_turn();
    kfree(draws);
    return error;
}

int gpu_read(struct file *file, uint64_t user_colours)
{
    struct image *image = (struct image *)file->inode;
    take_turn();
    int error = image->width == 0 ? -EINVAL
                                  : card->operations->read(image->context, user_colours);
    end_turn();
    return error;
}

/* --- The screen ------------------------------------------------------------ */

static bool is_within(const struct display_area *area, unsigned width, unsigned height)
{
    return area->x >= 0 && area->y >= 0 && area->width > 0 && area->height > 0 &&
           (unsigned)area->x <= width && (unsigned)area->width <= width - (unsigned)area->x &&
           (unsigned)area->y <= height && (unsigned)area->height <= height - (unsigned)area->y;
}

int gpu_show(struct file *file, uint64_t user_areas, uint64_t count, uint64_t flags)
{
    struct image *image = (struct image *)file->inode;
    struct display_area areas[GPU_MAX_AREAS];
    struct screen_picture screen;
    if (count > GPU_MAX_AREAS || flags & ~(uint64_t)GPU_SMOOTH)
        return -EINVAL;
    if (!copy_from_user(areas, user_areas, count * sizeof(areas[0])))
        return -EFAULT;
    if (!screen_get_picture(&screen))
        return -ENODEV;
    for (uint64_t i = 0; i < count; i++) {
        if (!is_within(&areas[i], screen.width, screen.height))
            return -EINVAL;
    }
    take_turn();
    int error = image->width == 0 ? -EINVAL : 0;
    for (uint64_t i = 0; i < count && !error; i++)
        error = is_within(&areas[i], image->width, image->height) ? 0 : -EINVAL;
    if (!error && count > 0)
        error = card->operations->show(image->context, &screen, areas, (unsigned)count,
                                       flags & GPU_SMOOTH);
    end_turn();
    return error;
}

void gpu_finish(void)
{
    if (!card)
        return;
    take_turn();
    card->operations->finish(card);
    end_turn();
}

/* --- How busy it is -------------------------------------------------------- */

static uint64_t busy_ticks; /* changed only by the interrupt handler */

bool gpu_is_there(void)
{
    return card != NULL;
}

uint64_t gpu_busy_ticks(void)
{
    return __atomic_load_n(&busy_ticks, __ATOMIC_RELAXED);
}

void gpu_tick(void)
{
    if (card && card->operations->is_busy(card))
        __atomic_store_n(&busy_ticks, busy_ticks + 1, __ATOMIC_RELAXED);
}

/* --------------------------------------------------------------------------- */

bool gpu_register(struct gpu_card *new_card)
{
    if (card)
        return false;
    card = new_card;
    return true;
}
