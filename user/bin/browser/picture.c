#include "browser.h"

/*
 * The pictures of a page: which there are, how large they are in the layout, and which of them are
 * needed. Those that are far away from what can be seen are only loaded when they come closer.
 */

#define MAX_PICTURES 4000

/* How large pictures have been that were loaded before. So if a page is visited again, everything
 * is at the same place from the start. */
static struct {
    uint32_t hash;
    int width, height;
    bool lacks_size;
} known[1024];

void picture_remember(const struct picture *picture)
{
    size_t index = picture->hash % (sizeof(known) / sizeof(known[0]));
    known[index].hash = picture->hash;
    known[index].width = picture->width;
    known[index].height = picture->height;
    known[index].lacks_size = picture->lacks_size;
}

struct picture *page_picture(struct page *page, struct text address)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < address.length; i++)
        hash = (hash ^ (uint8_t)address.start[i]) * 16777619u;
    struct picture **list = &page->pictures[hash % PICTURE_LISTS];
    for (struct picture *picture = *list; picture; picture = picture->next) {
        if (picture->hash == hash && strlen(picture->address) == address.length &&
            memcmp(picture->address, address.start, address.length) == 0)
            return picture;
    }
    if (address.length == 0 || page->picture_count >= MAX_PICTURES)
        return NULL;
    struct picture *picture = arena_get(&page->arena, sizeof(*picture));
    picture->address = arena_copy(&page->arena, address.start, address.length);
    picture->hash = hash;
    size_t index = hash % (sizeof(known) / sizeof(known[0]));
    if (known[index].hash == hash) {
        picture->width = known[index].width;
        picture->height = known[index].height;
        picture->lacks_size = known[index].lacks_size;
    }
    picture->next = *list;
    *list = picture;
    page->picture_count++;
    return picture;
}

/* --- Which one an element shows ---------------------------------------------------- */

/* Choose from "small.png 400w, large.png 800w": one that is wide enough, but not much more. */
static struct text choose_source(const char *set)
{
    enum { ENOUGH = 640 };
    struct text best = { 0 };
    int best_width = 0;
    while (*set) {
        while (is_blank(*set) || *set == ',')
            set++;
        struct text address = { set, 0 };
        while (*set && !is_blank(*set))
            set++;
        address.length = (size_t)(set - address.start);
        bool is_last = false;
        while (address.length > 0 && address.start[address.length - 1] == ',') {
            address.length--;
            is_last = true;
        }
        int width = 0;
        while (!is_last && *set && *set != ',') {
            if (is_digit(*set)) {
                int number = parse_int(set, 0);
                while (is_digit(*set) || *set == '.')
                    set++;
                width = *set == 'x' ? (number == 1 ? ENOUGH : ENOUGH * number) : number;
                continue;
            }
            set++;
        }
        bool is_better = best_width < ENOUGH ? width > best_width
                                             : width >= ENOUGH && width < best_width;
        if (address.length > 0 && (!best.start || is_better)) {
            best = address;
            best_width = width;
        }
    }
    return best;
}

bool is_picture_type(struct text type)
{
    static const char *const types[] = { "image/png", "image/jpeg", "image/jpg", "image/gif",
                                         "image/webp", "image/svg+xml" };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        if (text_is(type, types[i]))
            return true;
    }
    return false;
}

/* The sources beside an <img> in a <picture>, of which we only take those that we can show. */
static struct text find_source(const struct node *image)
{
    const struct node *around = image->parent;
    struct text found = { 0 };
    for (const struct node *node = around ? around->first : NULL; node && !found.start;
         node = node->next) {
        const char *set = node->name && node->tag == TAG_SOURCE ? node_attribute(node, "srcset")
                                                                : NULL;
        const char *type = set ? node_attribute(node, "type") : NULL;
        if (set && (!type || is_picture_type((struct text){ type, strlen(type) })))
            found = choose_source(set);
    }
    return found;
}

static bool is_placeholder(const char *address)
{
    return !address || !address[0] || strncmp(address, "data:image/gif", 14) == 0 ||
           strncmp(address, "data:image/svg", 14) == 0;
}

void picture_find(struct page *page, struct node *node)
{
    const char *source = node_attribute(node, "src"), *set = node_attribute(node, "srcset");
    struct text address = { source, source ? strlen(source) : 0 };
    if (is_placeholder(source)) { /* scripts would replace it */
        const char *later = node_attribute(node, "data-src");
        struct text other = set ? choose_source(set) : find_source(node);
        if (!other.start && later)
            other = (struct text){ later, strlen(later) };
        if (other.start)
            address = other;
    }
    address = text_trim(address);
    if (address.length == 0)
        return;
    char resolved[URL_SIZE];
    if (address.length < 5 || memcmp(address.start, "data:", 5) != 0) {
        if (!url_resolve(page->base, arena_copy(&page->arena, address.start, address.length),
                         resolved))
            return;
        address = (struct text){ resolved, strlen(resolved) };
    }
    node->picture = page_picture(page, address);
}

/* --- Its size --------------------------------------------------------------------------- */

bool picture_is_shown(const struct node *node)
{
    return node->picture && node->picture->state != PICTURE_FAILED;
}

/* The width and height without what the page says, or at least how they are related. */
static void natural_size(const struct box *box, int *width, int *height, int64_t *across,
                         int64_t *down)
{
    const struct picture *picture = box->node->picture;
    *width = zoomed(picture->width);
    *height = zoomed(picture->height);
    *across = picture->width;
    *down = picture->height;
    int aspect = box->style->aspect;
    if (aspect > 0 || (aspect < 0 && !*across)) {
        *across = aspect > 0 ? aspect : -aspect;
        *down = FIXED_ONE;
    } else if (!*across) { /* it is not there yet, but maybe the page knows */
        const char *w = node_attribute(box->node, "width");
        const char *h = node_attribute(box->node, "height");
        bool is_known = w && h && !text_contains((struct text){ w, strlen(w) }, "%") &&
                        !text_contains((struct text){ h, strlen(h) }, "%");
        *across = is_known ? parse_int(w, 0) : 0;
        *down = is_known ? parse_int(h, 0) : 0;
    }
    if (*across <= 0 || *down <= 0)
        *across = *down = 0;
}

static int scaled(int64_t size, int64_t by, int64_t divisor)
{
    int64_t result = (size * by + divisor / 2) / divisor;
    return result > 0xFFFFF ? 0xFFFFF : (int)result;
}

int picture_width(const struct box *box)
{
    int width, height, extra = box_extra_height(box);
    int64_t across, down;
    natural_size(box, &width, &height, &across, &down);
    int wanted = box_wanted_height(box);
    if (across == 0)
        return width;
    if (wanted >= 0)
        return scaled(box_limit_height(box, wanted) - extra, across, down);
    int natural = scaled(width, down, across);
    int limited = box_limit_height(box, natural + extra) - extra;
    return limited == natural ? width : scaled(limited, across, down);
}

int picture_height(const struct box *box, int content_width)
{
    int width, height;
    int64_t across, down;
    natural_size(box, &width, &height, &across, &down);
    return across == 0 ? height : scaled(content_width, down, across);
}

struct area picture_fit(enum fit fit, struct size x, struct size y, int width, int height,
                        struct area area)
{
    if (width <= 0 || height <= 0 || area.width <= 0 || area.height <= 0)
        return (struct area){ 0 };
    if (fit == FIT_FILL)
        return area;
    if (fit == FIT_SCALE_DOWN)
        fit = width <= area.width && height <= area.height ? FIT_NONE : FIT_CONTAIN;
    struct area result = { 0, 0, width, height };
    if (fit != FIT_NONE) {
        bool by_width = (int64_t)area.width * height < (int64_t)area.height * width;
        if (by_width == (fit == FIT_CONTAIN))
            result.width = area.width, result.height = scaled(area.width, height, width);
        else
            result.height = area.height, result.width = scaled(area.height, width, height);
    }
    result.x = area.x + size_in(x, area.width - result.width);
    result.y = area.y + size_in(y, area.height - result.height);
    return result;
}

struct area picture_tile(const struct style *style, struct area area)
{
    int width = zoomed(style->picture->width), height = zoomed(style->picture->height);
    enum fit fit = (enum fit)style->picture_fit;
    if (width <= 0 || height <= 0)
        return (struct area){ 0 };
    if (fit == FIT_FILL) {
        bool has_width = style->picture_width.kind == SIZE_LENGTH;
        bool has_height = style->picture_height.kind == SIZE_LENGTH;
        int across = has_width ? size_in(style->picture_width, area.width) : width;
        int down = has_height ? size_in(style->picture_height, area.height) : height;
        if (has_width && !has_height)
            down = scaled(across, height, width);
        if (has_height && !has_width)
            across = scaled(down, width, height);
        width = across > 0 ? across : 1;
        height = down > 0 ? down : 1;
        fit = FIT_NONE;
    }
    return picture_fit(fit, style->picture_x, style->picture_y, width, height, area);
}

struct area gradient_tile(const struct style *style, struct area area)
{
    bool has_width = style->picture_width.kind == SIZE_LENGTH;
    bool has_height = style->picture_height.kind == SIZE_LENGTH;
    int width = has_width ? size_in(style->picture_width, area.width) : area.width;
    int height = has_height ? size_in(style->picture_height, area.height) : area.height;
    return picture_fit(FIT_NONE, style->picture_x, style->picture_y, width, height, area);
}

struct area tile_range(struct area tile, enum repeat repeat)
{
    struct area drawn = drawn_area(), range = { tile.x, tile.y, 1, 1 };
    if (tile.width <= 0 || tile.height <= 0 || drawn.width <= 0)
        return (struct area){ 0 };
    if (repeat != REPEAT_NONE && repeat != REPEAT_Y) {
        range.x = drawn.x - ((drawn.x - tile.x) % tile.width + tile.width) % tile.width;
        range.width = drawn.x + drawn.width - range.x;
    }
    if (repeat != REPEAT_NONE && repeat != REPEAT_X) {
        range.y = drawn.y - ((drawn.y - tile.y) % tile.height + tile.height) % tile.height;
        range.height = drawn.y + drawn.height - range.y;
    }
    return range;
}

/* --- Which are needed --------------------------------------------------------------------- */

static struct {
    struct page *page;
    int top, bottom; /* of what can be seen */
} viewer;

/* The smallest area with two others in it. An area without a size is none. */
static struct area area_around(struct area a, struct area b)
{
    if (a.width <= 0 || a.height <= 0)
        return b;
    if (b.width <= 0 || b.height <= 0)
        return a;
    int x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y;
    int right = a.x + a.width > b.x + b.width ? a.x + a.width : b.x + b.width;
    int bottom = a.y + a.height > b.y + b.height ? a.y + a.height : b.y + b.height;
    return (struct area){ x, y, right - x, bottom - y };
}

/* Take note of where a picture is, and how large. */
static void use(struct picture *picture, struct area place, int width, int height)
{
    picture->used_width = picture->used_width > width ? picture->used_width : width;
    picture->used_height = picture->used_height > height ? picture->used_height : height;
    bool is_seen = place.y <= viewer.bottom && place.y + place.height >= viewer.top;
    if (is_seen && picture->changes)
        picture->place = area_around(picture->place, place);
    int distance = place.y > viewer.bottom ? place.y - viewer.bottom
                 : place.y + place.height < viewer.top ? viewer.top - place.y - place.height : 0;
    picture->distance = distance < picture->distance ? distance : picture->distance;
}

static void look_at(const struct box *box)
{
    if (box->type == BOX_TEXT || box->type == BOX_BREAK)
        return;
    const struct style *style = box->style;
    struct area area = { box->x, box->y, box->width, box->height };
    bool is_visible = style->visibility == 0 && !style->is_transparent && !box->is_anonymous;
    if (is_visible && style->picture && (area.width > 0 || box->type == BOX_INLINE)) {
        struct area tile = picture_tile(style, area);
        if (style == viewer.page->canvas) /* it is behind all that can be seen */
            area = (struct area){ 0, viewer.top, viewer.page->width, viewer.bottom - viewer.top };
        use(style->picture, area, tile.width, tile.height);
    }
    if (is_visible && box->type == BOX_PICTURE) {
        struct area inside = box_content(box);
        const struct picture *picture = box->node->picture;
        struct area shown = picture_fit((enum fit)style->object_fit, style->object_x,
                                        style->object_y,
                                        picture->width ? zoomed(picture->width) : 1,
                                        picture->height ? zoomed(picture->height) : 1, inside);
        if (!picture->width) /* it will be cut off maybe, but how is not known */
            shown = (struct area){ 0 };
        if (!picture->width || (shown.width > 0 && shown.height > 0))
            use(box->node->picture, area, shown.width, shown.height);
    }
    for (const struct box *child = box->first; child; child = child->next)
        look_at(child);
}

void pictures_look(struct page *page, int top, int height)
{
    viewer.page = page;
    viewer.top = top;
    viewer.bottom = top + height;
    for (int i = 0; i < PICTURE_LISTS; i++) {
        for (struct picture *picture = page->pictures[i]; picture; picture = picture->next) {
            picture->used_width = picture->used_height = 0;
            picture->distance = INT32_MAX;
            picture->place = (struct area){ 0 };
        }
    }
    if (page->box)
        look_at(page->box);
}

struct picture *pictures_next(struct page *page, int most_distance)
{
    struct picture *next = NULL;
    int next_distance = 0;
    for (int i = 0; i < PICTURE_LISTS; i++) {
        for (struct picture *picture = page->pictures[i]; picture; picture = picture->next) {
            /* If it is shown larger than before, there may be more to see. */
            bool is_larger = picture->used_width > picture->stored_width ||
                             picture->used_height > picture->stored_height;
            bool is_other = picture->used_width != picture->stored_width ||
                            picture->used_height != picture->stored_height;
            bool is_better = picture->is_drawing
                                 ? is_other && picture->used_width > 0 && picture->used_height > 0
                                 : is_larger && picture->factor > 1;
            bool is_wanted = picture->state == PICTURE_NEW ||
                             (picture->state == PICTURE_READY && is_better &&
                              !picture->is_reduced_always);
            int distance = picture->is_wanted ? 0 : picture->distance;
            if (is_wanted && distance <= most_distance && (!next || distance < next_distance)) {
                next = picture;
                next_distance = distance;
            }
        }
    }
    return next;
}

static void drop(struct picture *picture)
{
    free(picture->pixels);
    picture->pixels = NULL;
    picture->changes = NULL;
    if (picture->state == PICTURE_READY)
        picture->state = PICTURE_NEW;
}

bool pictures_drop(struct page *page, int distance)
{
    bool has_dropped = false;
    for (int i = 0; i < PICTURE_LISTS; i++) {
        for (struct picture *picture = page->pictures[i]; picture; picture = picture->next) {
            if (!picture->pixels || picture->is_wanted || picture->distance < distance)
                continue;
            drop(picture);
            has_dropped = true;
        }
    }
    return has_dropped;
}

/* Make the picture smaller in its own memory: each pixel becomes the average of several. */
static void reduce(struct picture *picture, int factor)
{
    int width = picture->stored_width, height = picture->stored_height;
    int new_width = (width + factor - 1) / factor, new_height = (height + factor - 1) / factor;
    size_t size = (size_t)new_width * (size_t)new_height * sizeof(uint32_t);
    uint32_t *pixels = memory_get(size, true);
    if (!pixels)
        return;
    for (int y = 0; y < new_height; y++) {
        for (int x = 0; x < new_width; x++) {
            uint32_t sums[4] = { 0 }, count = 0;
            for (int row = y * factor; row < (y + 1) * factor && row < height; row++) {
                const uint32_t *source = picture->pixels + (size_t)row * (size_t)width;
                for (int i = x * factor; i < (x + 1) * factor && i < width; i++, count++) {
                    for (int c = 0; c < 4; c++)
                        sums[c] += source[i] >> (8 * c) & 0xFF;
                }
            }
            uint32_t result = 0;
            for (int c = 0; c < 4; c++)
                result |= (sums[c] + count / 2) / count << (8 * c);
            pixels[(size_t)y * (size_t)new_width + (size_t)x] = result;
        }
    }
    free(picture->pixels);
    picture->pixels = pixels;
    picture->stored_width = new_width;
    picture->stored_height = new_height;
    picture->factor *= factor;
}

void pictures_reduce(struct page *page)
{
    for (int i = 0; i < PICTURE_LISTS; i++) {
        for (struct picture *picture = page->pictures[i]; picture; picture = picture->next) {
            if (!picture->pixels || !picture->used_width || !picture->used_height ||
                picture->changes || picture->is_drawing)
                continue;
            int across = picture->stored_width / picture->used_width;
            int down = picture->stored_height / picture->used_height;
            int factor = across < down ? across : down;
            if (factor > 100) /* so that the sums do not overflow */
                factor = 100;
            if (factor > 1)
                reduce(picture, factor);
        }
    }
}

/* --- Those that move ---------------------------------------------------------------------- */

#define MAX_LATE 1000 /* in milliseconds. A picture that is later does not try to catch up. */

/* Read a change. Returns the next one, or NULL if it makes no sense. */
static const uint8_t *read_change(const struct picture *picture, const uint8_t *at,
                                  const uint8_t *end, struct change *change)
{
    int width = picture->stored_width, height = picture->stored_height;
    if ((size_t)(end - at) < sizeof(*change))
        return NULL;
    memcpy(change, at, sizeof(*change));
    at += sizeof(*change);
    if (change->delay <= 0 || change->x < 0 || change->y < 0 || change->width < 0 ||
        change->height < 0 || change->width > width || change->height > height ||
        change->x > width - change->width || change->y > height - change->height)
        return NULL;
    size_t size = (size_t)change->width * (size_t)change->height * sizeof(uint32_t);
    return size <= (size_t)(end - at) ? at + size : NULL;
}

void picture_take(struct picture *picture, const struct decoded *decoded, void *data)
{
    free(picture->pixels);
    picture->pixels = data;
    picture->width = decoded->width;
    picture->height = decoded->height;
    picture->stored_width = decoded->stored_width;
    picture->stored_height = decoded->stored_height;
    picture->factor = decoded->factor;
    picture->is_opaque = decoded->is_opaque;
    picture->is_drawing = decoded->is_drawing;
    picture->lacks_size = decoded->lacks_size;

    size_t count = (size_t)picture->stored_width * (size_t)picture->stored_height;
    const uint8_t *changes = (const uint8_t *)(picture->pixels + count), *at = changes;
    const uint8_t *end = changes + decoded->changes_size;
    struct change change;
    for (int i = 0; i < decoded->change_count && at; i++)
        at = read_change(picture, at, end, &change);
    picture->changes = picture->next_change = decoded->change_count > 1 && at ? changes : NULL;
    picture->change_count = decoded->change_count;
    picture->rounds = decoded->rounds;
    picture->frame = picture->round = 0;
    picture->change_time = 0;
}

/* Returns whether there is something to see. */
static bool move(struct picture *picture, uint64_t now)
{
    bool has_changed = false;
    struct change change;
    for (;;) {
        /* What is after the last one does not matter here, as all have been checked. */
        memcpy(&change, picture->next_change, sizeof(change));
        if (!picture->change_time || now > picture->change_time + MAX_LATE)
            picture->change_time = now + (uint64_t)change.delay;
        if (now < picture->change_time)
            return has_changed;
        bool is_last = picture->frame == picture->change_count - 1;
        if (is_last && picture->rounds && picture->round + 1 >= picture->rounds) {
            picture->changes = NULL; /* it stays like this */
            return has_changed;
        }
        const uint8_t *pixels = picture->next_change + sizeof(change);
        size_t row = (size_t)change.width * sizeof(uint32_t);
        for (int y = change.y; y < change.y + change.height; y++, pixels += row)
            memcpy(picture->pixels + (size_t)y * (size_t)picture->stored_width + change.x, pixels,
                   row);
        picture->frame = is_last ? 0 : picture->frame + 1;
        picture->round += is_last;
        picture->next_change = is_last ? picture->changes : pixels;
        memcpy(&change, picture->next_change, sizeof(change));
        picture->change_time += (uint64_t)change.delay;
        has_changed = true;
    }
}

bool pictures_move(struct page *page, uint64_t now, void (*moved)(struct area area))
{
    bool has_some = false;
    for (int i = 0; i < PICTURE_LISTS; i++) {
        for (struct picture *picture = page->pictures[i]; picture; picture = picture->next) {
            if (!picture->changes || picture->place.width <= 0 || picture->place.height <= 0)
                continue;
            if (move(picture, now))
                moved(picture->place);
            has_some |= picture->changes != NULL;
        }
    }
    return has_some;
}

void pictures_free(struct page *page)
{
    for (int i = 0; i < PICTURE_LISTS; i++) {
        for (struct picture *picture = page->pictures[i]; picture; picture = picture->next) {
            free(picture->pixels);
            picture->pixels = NULL;
            picture->changes = NULL;
        }
    }
}
