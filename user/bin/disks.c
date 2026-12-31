#include <gui.h>

/*
 * A window for disks: disks
 * It lists them along with their partitions, shows how the selected one is
 * divided, and can mount, unmount and format them, and create and delete partitions. Mounting and
 * formatting are left to mount and mkfs, which run in the background, as they can take a while.
 */

#define BUTTONS_HEIGHT 38
#define BUTTON_WIDTH   84
#define BUTTON_HEIGHT  26
#define ROW_HEIGHT     42
#define INDENT         28 /* of partitions */
#define PANEL_HEIGHT   86 /* below the list */
#define MAP_MARGIN     10
#define MAP_HEIGHT     44

/* New partitions start and end at multiples of this, as is usual. */
#define MIB (1ul << 20)

#define COLOUR_USED 0x99CCCC /* the part of a disk that is taken by files */

/* A line of the list. */
struct entry {
    /* For free space, only the place is that of a partition, and the rest that of its disk. */
    struct disk_info disk;
    bool is_free;
    int whole;           /* the index of the disk that it is on, its own, or -1 if unplugged */
    uint64_t whole_size; /* of that disk */
};

struct disks {
    struct window window;
    int width, height; /* of the content */

    struct entry *list; /* every disk is followed by what is on it, in that order */
    int count;
    int selected;         /* or -1 */
    struct scrollbar bar; /* in rows */

    int used, pressed; /* buttons, or -1 */

    /* What the user is being asked about. The name could soon belong to another disk, if this one
     * is unplugged, so this has to be looked at again before something is done. */
    struct entry target;
    bool target_lost;
    uint64_t new_start, new_size; /* of a partition to be created */
    int mount_flags;
    char label[DISK_LABEL_MAX + 1];

    const char *working;     /* what is being done in the background, or NULL */
    char created[PATH_MAX];  /* the directory that has been made for it, or empty */
};

static struct disks *disks_window; /* the only one, or NULL when it has been closed */

/* --- The list -------------------------------------------------------------- */

/* Whether a partition is on a disk: the name of the disk ends with a letter, and that of the
 * partition goes on with a number. */
static bool is_part_of(const struct disk_info *partition, const struct disk_info *disk)
{
    size_t length = strlen(disk->name);
    return partition->type == DISK_PARTITION && disk->type != DISK_PARTITION &&
           strncmp(partition->name, disk->name, length) == 0 && partition->name[length] >= '0' &&
           partition->name[length] <= '9';
}

static bool is_same(const struct entry *a, const struct entry *b)
{
    return a->is_free == b->is_free && a->whole_size == b->whole_size &&
           a->disk.type == b->disk.type && a->disk.size == b->disk.size &&
           a->disk.start == b->disk.start && strcmp(a->disk.name, b->disk.name) == 0 &&
           strcmp(a->disk.model, b->disk.model) == 0;
}

/* Whether it is a partition, or free space, of the disk with this index. */
static bool is_on(const struct disks *disks, int index, int whole)
{
    return index < disks->count && index != whole && disks->list[index].whole == whole;
}

/* Get all disks, in the order in which the system has them. Returns how many, or an error. */
static int read_disks(struct disk_info **result)
{
    static struct disk_info disk;
    struct disk_info *list = NULL;
    int count = 0, room = 0, status;
    while ((status = disk_info((unsigned)count, &disk)) == 1) {
        if (count == room) {
            room = room ? 2 * room : 8;
            struct disk_info *larger = malloc((size_t)room * sizeof(*list));
            if (!larger) {
                status = -ENOMEM;
                break;
            }
            memcpy(larger, list, (size_t)count * sizeof(*list));
            free(list);
            list = larger;
        }
        memcpy(&list[count++], &disk, sizeof(disk));
    }
    if (status < 0) {
        free(list);
        return status;
    }
    *result = list;
    return count;
}

static void set_entry(struct entry *entry, const struct disk_info *disk, int whole,
                      uint64_t whole_size)
{
    memcpy(&entry->disk, disk, sizeof(*disk));
    entry->whole = whole;
    entry->whole_size = whole_size;
}

/* Find the part between two places that a new partition can take. Returns false if it is too small
 * to be of use. Smaller gaps are also part of how logical partitions are stored. */
static bool find_space(uint64_t from, uint64_t to, uint64_t *start, uint64_t *size)
{
    *start = (from + MIB - 1) / MIB * MIB;
    uint64_t end = to / MIB * MIB;
    *size = end > *start ? end - *start : 0;
    return *size >= 2 * MIB;
}

/* Where the space for partitions ends. A GPT has a copy at the end of the disk. */
static uint64_t end_of_space(const struct disk_info *disk, enum partition_table table)
{
    return table == TABLE_MBR || disk->size < MIB ? disk->size : disk->size - MIB / 2;
}

/* Add free space to the list if there is some. Returns how many entries this makes. */
static int add_space(struct entry *entry, const struct entry *disk, int whole, uint64_t from,
                     uint64_t to)
{
    uint64_t start, size;
    if (!find_space(from, to, &start, &size))
        return 0;
    set_entry(entry, &disk->disk, whole, disk->whole_size);
    entry->is_free = true;
    entry->disk.type = DISK_PARTITION;
    entry->disk.start = start;
    entry->disk.size = size;
    entry->disk.path[0] = '\0';
    return 1;
}

/* Put partitions and free space after their disks. Partitions whose disk has been unplugged come
 * last. The list has to be zero before, and needs room for twice as many. Returns the new count. */
static int sort(const struct disk_info *from, struct entry *to, int count)
{
    int done = 0;
    for (int i = 0; i < count; i++) {
        const struct disk_info *disk = &from[i];
        if (disk->type == DISK_PARTITION)
            continue;
        int whole = done++;
        set_entry(&to[whole], disk, whole, disk->size);
        bool has_space = disk->table != TABLE_NONE && disk->size > 0;
        uint64_t end = MIB, last_start = 0;
        for (;;) {
            const struct disk_info *next = NULL; /* the partition after the last one */
            for (int j = 0; j < count; j++) {
                if (is_part_of(&from[j], disk) && from[j].start > last_start &&
                    (!next || from[j].start < next->start))
                    next = &from[j];
            }
            if (has_space)
                done += add_space(&to[done], &to[whole], whole, end,
                                  next ? next->start : end_of_space(disk, disk->table));
            if (!next)
                break;
            set_entry(&to[done++], next, whole, disk->size);
            last_start = next->start;
            end = next->start + next->size;
        }
    }
    for (int i = 0; i < count; i++) {
        bool has_disk = from[i].type != DISK_PARTITION;
        for (int j = 0; j < count && !has_disk; j++)
            has_disk = is_part_of(&from[i], &from[j]);
        if (!has_disk)
            set_entry(&to[done++], &from[i], -1, 0);
    }
    return done;
}

static struct area list_area(const struct disks *disks)
{
    return (struct area){ 0, BUTTONS_HEIGHT, disks->width - SCROLLBAR_WIDTH,
                          disks->height - BUTTONS_HEIGHT - PANEL_HEIGHT };
}

static void update_bar(struct disks *disks)
{
    disks->bar.total = disks->count;
    disks->bar.visible = (list_area(disks).height - 2) / ROW_HEIGHT;
    scrollbar_move(&disks->bar, disks->bar.position);
}

static void select_disk(struct disks *disks, int index)
{
    if (index >= disks->count)
        index = disks->count - 1;
    disks->selected = index;
    if (index >= 0 && index < disks->bar.position)
        scrollbar_move(&disks->bar, index);
    else if (index >= disks->bar.position + disks->bar.visible)
        scrollbar_move(&disks->bar, index - disks->bar.visible + 1);
    window_changed(&disks->window);
}

/* Look at the disks again. If that is not possible, what was known before stays. */
static void refresh(struct disks *disks)
{
    struct disk_info *found = NULL;
    int count = read_disks(&found);
    if (count < 0)
        return;
    size_t size = 2 * (size_t)count * sizeof(struct entry);
    struct entry *list = malloc(size + 1);
    if (!list) {
        free(found);
        return;
    }
    memset(list, 0, size); /* also what is between the fields, to compare it */
    count = sort(found, list, count);
    free(found);
    if (count == disks->count &&
        memcmp(list, disks->list, (size_t)count * sizeof(*list)) == 0) {
        free(list);
        return;
    }

    /* Select the same again, or what now is in its place on the disk. */
    char name[DISK_NAME_SIZE] = "", whole_name[DISK_NAME_SIZE] = "";
    uint64_t start = 0;
    if (disks->selected >= 0) {
        const struct entry *selected = &disks->list[disks->selected];
        strcpy(name, selected->disk.name);
        start = selected->disk.start;
        if (selected->whole >= 0)
            strcpy(whole_name, disks->list[selected->whole].disk.name);
    }
    free(disks->list);
    disks->list = list;
    disks->count = count;
    disks->selected = count > 0 ? 0 : -1;
    bool target_exists = false, found_same = false;
    for (int i = 0; i < count; i++) {
        const struct entry *entry = &list[i];
        bool same_disk = entry->whole >= 0 &&
                         strcmp(list[entry->whole].disk.name, whole_name) == 0;
        if (strcmp(entry->disk.name, name) == 0 && entry->disk.start == start) {
            disks->selected = i;
            found_same = true;
        } else if (!found_same && same_disk && entry->disk.start <= start) {
            disks->selected = i;
        }
        target_exists |= is_same(entry, &disks->target);
    }
    disks->target_lost |= !target_exists;
    update_bar(disks);
    window_changed(&disks->window);
}

/* Look for disks that have been plugged in, unplugged, mounted and so on. */
static void look_at_disks(void)
{
    if (disks_window)
        refresh(disks_window);
}

/* --- What can be done ------------------------------------------------------ */

static const struct entry *selected_entry(const struct disks *disks)
{
    return disks->selected >= 0 ? &disks->list[disks->selected] : NULL;
}

/* Whether a disk, one of its partitions, or the disk that it is on is mounted. */
static bool is_in_use(const struct disks *disks, const struct entry *entry)
{
    for (int i = 0; i < disks->count; i++) {
        const struct entry *other = &disks->list[i];
        bool overlaps = other == entry || (entry->whole >= 0 && other->whole == entry->whole &&
                                           (entry == &disks->list[entry->whole] ||
                                            other == &disks->list[entry->whole]));
        if (other->disk.path[0] && overlaps)
            return true;
    }
    return false;
}

/* Whether something could be done with it that needs it for itself. */
static bool is_available(const struct disks *disks)
{
    const struct entry *entry = selected_entry(disks);
    return entry && entry->disk.size > 0 && !disks->working && !is_in_use(disks, entry);
}

static bool can_open(const struct disks *disks)
{
    const struct entry *entry = selected_entry(disks);
    return entry && entry->disk.path[0] && entry->disk.size > 0;
}

static bool can_mount(const struct disks *disks)
{
    return is_available(disks) && !selected_entry(disks)->is_free;
}

static bool can_unmount(const struct disks *disks)
{
    const struct entry *entry = selected_entry(disks);
    return entry && entry->disk.path[0] && !disks->working;
}

static bool can_format(const struct disks *disks)
{
    return can_mount(disks) && selected_entry(disks)->disk.type != DISK_OPTICAL;
}

/* A new partition takes free space, or a disk that has no partition table yet. */
static bool can_create(const struct disks *disks)
{
    const struct entry *entry = selected_entry(disks);
    uint64_t start, size;
    return is_available(disks) &&
           (entry->is_free ||
            (entry->disk.type == DISK_HARD && entry->disk.table == TABLE_NONE &&
             find_space(MIB, end_of_space(&entry->disk, TABLE_GPT), &start, &size)));
}

static bool can_delete(const struct disks *disks)
{
    return can_mount(disks) && selected_entry(disks)->disk.type == DISK_PARTITION;
}

/* --- Doing it -------------------------------------------------------------- */

static void set_target(struct disks *disks)
{
    disks->target = *selected_entry(disks);
    disks->target_lost = false;
}

/* Make sure that the target still is the disk that the user was asked about. */
static bool check_target(struct disks *disks)
{
    refresh(disks);
    if (!disks->target_lost)
        return true;
    char message[128];
    snprintf(message, sizeof(message),
             "%s has been unplugged or changed in the meantime. Nothing has been done.",
             disks->target.disk.name);
    dialog_error(&disks->window, message);
    return false;
}

static void on_finished(struct window *window, const char *errors)
{
    struct disks *disks = (struct disks *)window;
    if (disks) {
        disks->working = NULL;
        if (errors[0] && disks->created[0])
            remove(disks->created);
        window_changed(window);
    }
    look_at_disks();
    if (errors[0])
        dialog_error(window, errors);
}

static void work(struct disks *disks, char *const arguments[], const char *description)
{
    int error = task_start(arguments, &disks->window, on_finished);
    if (error) {
        char message[128];
        snprintf(message, sizeof(message), "%s cannot be started: %s.", arguments[0],
                 error_text(error));
        if (disks->created[0])
            remove(disks->created);
        dialog_error(&disks->window, message);
    } else {
        disks->working = description;
    }
    window_changed(&disks->window);
}

static void open_disk(struct window *window)
{
    const struct disks *disks = (const struct disks *)window;
    if (can_open(disks))
        launch(window, (char *const[]){ "files", (char *)selected_entry(disks)->disk.path, NULL });
}

/* Get a directory ready to mount something on. Returns NULL, or what is wrong with it. */
static const char *prepare_directory(struct disks *disks, const char *path)
{
    disks->created[0] = '\0';
    if (path[0] != '/')
        return "the path has to start with /";
    int error = mkdir(path);
    if (!error) {
        snprintf(disks->created, sizeof(disks->created), "%s", path);
        return NULL;
    }
    if (error != -EEXIST)
        return error_text(error);

    /* What is in there could not be reached any more, which would be bad for /bin. */
    struct directory_entry entry;
    int fd = open(path, O_RDONLY);
    int result = fd < 0 ? fd : read_directory(fd, &entry);
    if (fd >= 0)
        close(fd);
    return result < 0 ? error_text(result) : result == 1 ? "this folder is not empty" : NULL;
}

static void mount_target(struct window *window, const char *path)
{
    struct disks *disks = (struct disks *)window;
    if (!check_target(disks))
        return;
    const char *problem = prepare_directory(disks, path);
    if (problem) {
        char message[NAME_MAX + 128];
        snprintf(message, sizeof(message), "%s cannot be mounted on %s: %s.",
                 disks->target.disk.name, path, problem);
        dialog_error(window, message);
        return;
    }
    char directory[NAME_MAX + 1];
    snprintf(directory, sizeof(directory), "%s", path);
    if (disks->mount_flags & MOUNT_READ_ONLY) {
        char *const arguments[] = { "mount", "-r", disks->target.disk.name, directory, NULL };
        work(disks, arguments, "Mounting...");
    } else {
        char *const arguments[] = { "mount", disks->target.disk.name, directory, NULL };
        work(disks, arguments, "Mounting...");
    }
}

static void ask_for_directory(struct disks *disks, int flags)
{
    if (!can_mount(disks))
        return;
    set_target(disks);
    disks->mount_flags = flags;
    char directory[DISK_NAME_SIZE + 1] = "/mnt", message[128];
    for (int i = 0; i < disks->count; i++) {
        if (strcmp(disks->list[i].disk.path, "/mnt") == 0)
            snprintf(directory, sizeof(directory), "/%s", disks->target.disk.name);
    }
    snprintf(message, sizeof(message), "Folder in which the files on %s should appear%s:",
             disks->target.disk.name, flags & MOUNT_READ_ONLY ? ", without changing them" : "");
    dialog_ask(&disks->window, "Mount", message, directory, "Mount", mount_target);
}

static void mount_disk(struct window *window)
{
    ask_for_directory((struct disks *)window, 0);
}

static void mount_read_only(struct window *window)
{
    ask_for_directory((struct disks *)window, MOUNT_READ_ONLY);
}

static void unmount_disk(struct window *window)
{
    struct disks *disks = (struct disks *)window;
    if (!can_unmount(disks))
        return;
    const struct disk_info disk = selected_entry(disks)->disk;
    int error = unmount(disk.path);
    look_at_disks();
    if (!error)
        return;
    char message[256];
    if (error == -EBUSY)
        snprintf(message, sizeof(message),
                 "%s is in use. Close the programs that have a file on it open, and the terminals "
                 "that are in one of its folders.", disk.name);
    else
        snprintf(message, sizeof(message), "%s cannot be unmounted: %s.", disk.name,
                 error == -EINVAL ? "it is not mounted" : error_text(error));
    dialog_error(window, message);
}

static void format_target(struct window *window, const char *input)
{
    (void)input;
    struct disks *disks = (struct disks *)window;
    if (!check_target(disks))
        return;
    disks->created[0] = '\0';
    char *const arguments[] = { "mkfs", "-f", "-n", disks->label, disks->target.disk.name, NULL };
    work(disks, arguments, "Formatting...");
}

static void confirm_format(struct window *window, const char *label)
{
    struct disks *disks = (struct disks *)window;
    char message[300], size[24], partitions[48] = "";
    if (strlen(label) > DISK_LABEL_MAX) {
        snprintf(message, sizeof(message), "The name can have at most %d characters.",
                 DISK_LABEL_MAX);
        dialog_error(window, message);
        return;
    }
    if (!check_target(disks))
        return;
    snprintf(disks->label, sizeof(disks->label), "%s", label);
    int count = 0;
    for (int i = 0; i < disks->count; i++)
        count += is_part_of(&disks->list[i].disk, &disks->target.disk);
    if (count > 0)
        snprintf(partitions, sizeof(partitions), ", including its %d partition%s", count,
                 count == 1 ? "" : "s");
    format_size(size, sizeof(size), disks->target.disk.size);
    snprintf(message, sizeof(message),
             "Erase %s (%s%s%s)? Everything on it will be lost%s. This cannot be undone.",
             disks->target.disk.name, disks->target.disk.model,
             disks->target.disk.model[0] ? ", " : "", size, partitions);
    dialog_ask(window, "Format", message, NULL, "Erase", format_target);
}

static void ask_for_label(struct window *window)
{
    struct disks *disks = (struct disks *)window;
    if (!can_format(disks))
        return;
    set_target(disks);
    char message[128];
    snprintf(message, sizeof(message), "Format %s with FAT32. New name of the disk:",
             disks->target.disk.name);
    dialog_ask(window, "Format", message, "INFLUX", "Continue", confirm_format);
}

/* --- Partitions ------------------------------------------------------------ */

static void report_change(struct disks *disks, int error)
{
    char message[256];
    const char *name = disks->target.disk.name;
    int whole = disks->target.whole;
    if (error == -EBUSY)
        snprintf(message, sizeof(message),
                 "%s is in use. Partitions can only be created and deleted while nothing on the "
                 "disk is mounted.",
                 whole >= 0 && whole < disks->count ? disks->list[whole].disk.name : name);
    else if (error == -EEXIST)
        snprintf(message, sizeof(message),
                 "There can be no new partition here, as this space belongs to another one, such "
                 "as an extended partition.");
    else if (error == -ENOSPC)
        snprintf(message, sizeof(message),
                 "The partition table of %s has no room for this partition. The older kind, MBR, "
                 "can only have four.", name);
    else
        snprintf(message, sizeof(message), "The partitions of %s cannot be changed: %s.", name,
                 error_text(error));
    dialog_error(&disks->window, message);
}

static void create_target(struct disks *disks, int flags);

static void erase_and_create(struct window *window, const char *input)
{
    (void)input;
    create_target((struct disks *)window, FORMAT_ERASE);
}

static void create_target(struct disks *disks, int flags)
{
    if (!check_target(disks))
        return;
    const struct disk_info disk = disks->target.disk;
    int error = create_partition(disk.name, disks->new_start, disks->new_size, flags);
    if (error == -ENOTEMPTY) {
        char message[300], size[24];
        format_size(size, sizeof(size), disk.size);
        snprintf(message, sizeof(message),
                 "%s has no partition table, but is not empty. Erase %s (%s, %s) to create one? "
                 "Everything on it will be lost. This cannot be undone.",
                 disk.name, disk.name, disk.model, size);
        dialog_ask(&disks->window, "New Partition", message, NULL, "Erase", erase_and_create);
        return;
    }
    look_at_disks();
    if (error) {
        report_change(disks, error);
        return;
    }
    for (int i = 0; i < disks->count; i++) {
        const struct entry *entry = &disks->list[i];
        if (!entry->is_free && entry->disk.start == disks->new_start && entry->whole >= 0 &&
            strcmp(disks->list[entry->whole].disk.name, disk.name) == 0)
            select_disk(disks, i);
    }
}

/* Read a number of MiB. Returns 0 if it is not one, or too large. */
static uint64_t parse_size(const char *text, uint64_t largest)
{
    uint64_t number = 0;
    for (; *text; text++) {
        if (*text < '0' || *text > '9')
            return 0;
        number = number * 10 + (uint64_t)(*text - '0');
        if (number > largest)
            return 0;
    }
    return number;
}

static void create_with_size(struct window *window, const char *input)
{
    struct disks *disks = (struct disks *)window;
    uint64_t largest = disks->new_size / MIB, size = parse_size(input, largest);
    if (size == 0) {
        char message[128];
        snprintf(message, sizeof(message), "The size has to be a whole number from 1 to %lu.",
                 largest);
        dialog_error(window, message);
        return;
    }
    disks->new_size = size * MIB;
    create_target(disks, 0);
}

static void ask_for_size(struct window *window)
{
    struct disks *disks = (struct disks *)window;
    if (!can_create(disks))
        return;
    set_target(disks);
    const struct disk_info *disk = &disks->target.disk;
    if (disks->target.is_free) {
        disks->new_start = disk->start;
        disks->new_size = disk->size;
    } else {
        find_space(MIB, end_of_space(disk, TABLE_GPT), &disks->new_start, &disks->new_size);
    }
    char message[128], size[24];
    snprintf(size, sizeof(size), "%lu", disks->new_size / MIB);
    snprintf(message, sizeof(message), "New partition on %s. Size in MiB, at most %s:",
             disk->name, size);
    dialog_ask(window, "New Partition", message, size, "Create", create_with_size);
}

static void delete_target(struct window *window, const char *input)
{
    (void)input;
    struct disks *disks = (struct disks *)window;
    if (!check_target(disks))
        return;
    int error = delete_partition(disks->target.disk.name);
    look_at_disks();
    if (error)
        report_change(disks, error);
}

static void ask_to_delete(struct window *window)
{
    struct disks *disks = (struct disks *)window;
    if (!can_delete(disks))
        return;
    set_target(disks);
    char message[200], size[24];
    format_size(size, sizeof(size), disks->target.disk.size);
    snprintf(message, sizeof(message),
             "Delete the partition %s (%s)? Everything on it will be lost. This cannot be undone.",
             disks->target.disk.name, size);
    dialog_ask(window, "Delete Partition", message, NULL, "Delete", delete_target);
}

/* --- Buttons and the menu -------------------------------------------------- */

static const struct {
    const char *text;
    void (*action)(struct window *window);
    bool (*is_enabled)(const struct disks *disks);
} buttons[] = {
    { "Open", open_disk, can_open },
    { "Mount...", mount_disk, can_mount },
    { "Unmount", unmount_disk, can_unmount },
    { "Format...", ask_for_label, can_format },
    { "New...", ask_for_size, can_create },
    { "Delete...", ask_to_delete, can_delete },
};

#define BUTTON_COUNT ((int)(sizeof(buttons) / sizeof(buttons[0])))

static struct area button_area(int button)
{
    return (struct area){ 6 + button * (BUTTON_WIDTH + 6), 6, BUTTON_WIDTH, BUTTON_HEIGHT };
}

static void open_menu(struct disks *disks, int x, int y)
{
    const struct menu_item items[] = {
        { "Open", ICON_OPEN, open_disk, !can_open(disks), false },
        { "Mount...", ICON_COUNT, mount_disk, !can_mount(disks), true },
        { "Mount Read-Only...", ICON_COUNT, mount_read_only, !can_mount(disks), false },
        { "Unmount", ICON_COUNT, unmount_disk, !can_unmount(disks), false },
        { "Format...", ICON_COUNT, ask_for_label, !can_format(disks), true },
        { "New Partition...", ICON_COUNT, ask_for_size, !can_create(disks), true },
        { "Delete Partition...", ICON_COUNT, ask_to_delete, !can_delete(disks), false },
    };
    window_menu(&disks->window, x, y, items, sizeof(items) / sizeof(items[0]));
}

/* --- The map --------------------------------------------------------------- */

/* The index of the whole disk that is selected or that the selected partition is on, or -1. */
static int mapped_disk(const struct disks *disks)
{
    const struct entry *entry = selected_entry(disks);
    return entry ? entry->whole : -1;
}

static struct area map_area(const struct disks *disks)
{
    return (struct area){ MAP_MARGIN, disks->height - MAP_MARGIN - MAP_HEIGHT,
                          disks->width - 2 * MAP_MARGIN, MAP_HEIGHT };
}

/* Where a disk or partition is on the map of the disk `whole`. */
static struct area part_area(const struct disks *disks, int whole, int index)
{
    struct area map = map_area(disks);
    const struct disk_info *part = &disks->list[index].disk;
    uint64_t size = disks->list[whole].disk.size;
    if (index == whole || size == 0)
        return map;
    int left = (int)(part->start / 512 * (uint64_t)map.width / (size / 512));
    int right = (int)((part->start + part->size) / 512 * (uint64_t)map.width / (size / 512));
    if (right < left + 4) /* even the smallest one should be seen */
        right = left + 4;
    if (right > map.width) {
        right = map.width;
        left = left > right - 4 ? right - 4 : left;
    }
    return (struct area){ map.x + left, map.y, right - left, map.height };
}

static void draw_part(const struct disks *disks, int whole, int index)
{
    const struct disk_info *disk = &disks->list[index].disk;
    struct area area = part_area(disks, whole, index);
    fill(area.x, area.y, area.width, area.height, COLOUR_PAPER);
    if (disk->path[0] && !disk->read_only && disk->size > 0 && disk->free_space <= disk->size) {
        uint64_t used = disk->size - disk->free_space;
        fill(area.x, area.y, (int)(used / 512 * (uint64_t)area.width / (disk->size / 512)),
             area.height, COLOUR_USED);
    }
    draw_outline(area.x, area.y, area.width, area.height, COLOUR_OUTLINE);

    char size[24];
    format_size(size, sizeof(size), disk->size);
    int room = area.width - 12;
    if (text_width(&font_bold, disk->name, strlen(disk->name)) <= room)
        draw_text(&font_bold, area.x + 7, area.y + 6, disk->name, strlen(disk->name),
                  COLOUR_TEXT);
    if (disk->size > 0 && text_width(&font_regular, size, strlen(size)) <= room)
        draw_text(&font_regular, area.x + 7, area.y + 22, size, strlen(size), COLOUR_TEXT);
}

static void draw_map(const struct disks *disks)
{
    int whole = mapped_disk(disks);
    if (whole < 0)
        return;
    struct area map = map_area(disks);
    if (is_on(disks, whole + 1, whole)) {
        fill_dotted(map.x, map.y, map.width, map.height, COLOUR_SHADE, COLOUR_FACE);
        draw_outline(map.x, map.y, map.width, map.height, COLOUR_OUTLINE);
        for (int i = whole + 1; is_on(disks, i, whole); i++) {
            if (!disks->list[i].is_free)
                draw_part(disks, whole, i);
        }
    } else {
        draw_part(disks, whole, whole);
    }
    struct area marked = part_area(disks, whole, disks->selected);
    for (int i = 0; i < 3 && 2 * i < marked.width; i++)
        draw_outline(marked.x + i, marked.y + i, marked.width - 2 * i, marked.height - 2 * i,
                     COLOUR_SELECTION);
}

/* The part of the map at a place, or -1. */
static int part_at(const struct disks *disks, int x, int y)
{
    int whole = mapped_disk(disks);
    if (whole < 0 || !area_contains(map_area(disks), x, y))
        return -1;
    for (int i = whole + 1; is_on(disks, i, whole); i++) {
        if (area_contains(part_area(disks, whole, i), x, y))
            return i;
    }
    return whole;
}

/* --- Drawing --------------------------------------------------------------- */

static void draw_shortened(const struct font *font, int x, int y, const char *text, int width,
                           uint32_t colour)
{
    static char shown[PATH_MAX + 128];
    if (width <= 0)
        return;
    shorten_text(font, text, width, shown, sizeof(shown));
    draw_text(font, x, y, shown, strlen(shown), colour);
}

static enum icon_name icon_of(const struct disk_info *disk)
{
    return disk->type == DISK_OPTICAL ? ICON_DISC
         : strncmp(disk->name, "usb", 3) == 0 ? ICON_REMOVABLE : ICON_DISK;
}

/* Say where a disk is mounted, or why it is not. */
static void describe(const struct entry *entry, char *text, size_t size)
{
    const struct disk_info *disk = &entry->disk;
    char space[24];
    if (entry->is_free)
        snprintf(text, size, "Room for a new partition");
    else if (disk->path[0] && disk->size == 0)
        snprintf(text, size, "Unplugged, but still mounted on %s", disk->path);
    else if (disk->size == 0)
        snprintf(text, size, disk->type == DISK_OPTICAL ? "No disc in the drive" : "Unplugged");
    else if (!disk->path[0])
        snprintf(text, size, "Not mounted");
    else if (disk->read_only)
        snprintf(text, size, "Mounted on %s, read-only", disk->path);
    else {
        format_size(space, sizeof(space), disk->free_space);
        snprintf(text, size, "Mounted on %s, %s free", disk->path, space);
    }
}

static void draw_row(const struct disks *disks, int index, int y, int width)
{
    static char text[PATH_MAX + 64];
    const struct entry *entry = &disks->list[index];
    const struct disk_info *disk = &entry->disk;
    const char *name = entry->is_free ? "Free space" : disk->name;
    bool selected = index == disks->selected;
    uint32_t colour = selected ? COLOUR_SELECTED : COLOUR_TEXT;
    int x = 8 + (disk->type == DISK_PARTITION ? INDENT : 0), text_x = x + 32 + 10;
    if (selected)
        fill(1, y, width - 2, ROW_HEIGHT, COLOUR_SELECTION);
    draw_icon(icon_of(disk), ICON_LARGE, x, y + (ROW_HEIGHT - 32) / 2, !entry->is_free);

    int right = width - 10;
    if (disk->size > 0) {
        format_size(text, sizeof(text), disk->size);
        right -= text_width(&font_regular, text, strlen(text));
        draw_text(&font_regular, right, y + 5, text, strlen(text), colour);
    }
    draw_text(&font_bold, text_x, y + 5, name, strlen(name), colour);
    int name_end = text_x + text_width(&font_bold, name, strlen(name)) + 10;
    draw_shortened(&font_regular, name_end, y + 5,
                   entry->is_free ? "" : disk->type == DISK_PARTITION ? "Partition" : disk->model,
                   right - 10 - name_end, colour);
    describe(entry, text, sizeof(text));
    draw_shortened(&font_regular, text_x, y + 21, text, width - 10 - text_x, colour);
}

/* The line above the map. */
static void draw_summary(const struct disks *disks)
{
    char text[128] = "There are no disks.", used[24], free_space[24];
    const struct entry *entry = selected_entry(disks);
    const struct disk_info *disk = entry ? &entry->disk : NULL;
    if (disks->working) {
        snprintf(text, sizeof(text), "%s", disks->working);
    } else if (disk && disk->path[0] && disk->size > 0) {
        const char *system = strcmp(disk->file_system, "fat32") == 0 ? "FAT32"
                           : strcmp(disk->file_system, "iso9660") == 0 ? "ISO 9660"
                           : disk->file_system;
        format_size(used, sizeof(used), disk->size - disk->free_space);
        format_size(free_space, sizeof(free_space), disk->free_space);
        if (disk->read_only)
            snprintf(text, sizeof(text), "%s: %s, read-only", disk->name, system);
        else
            snprintf(text, sizeof(text), "%s: %s, %s used, %s free", disk->name, system, used,
                     free_space);
    } else if (disk) {
        int whole = entry->whole, count = 0;
        for (int i = whole + 1; whole >= 0 && is_on(disks, i, whole); i++)
            count += !disks->list[i].is_free;
        if (whole >= 0 && disks->list[whole].disk.table != TABLE_NONE)
            snprintf(text, sizeof(text), "%s has %d partition%s (%s)", disks->list[whole].disk.name,
                     count, count == 1 ? "" : "s",
                     disks->list[whole].disk.table == TABLE_GPT ? "GPT" : "MBR");
        else
            snprintf(text, sizeof(text), "%s", disk->name);
    }
    draw_shortened(&font_regular, MAP_MARGIN, disks->height - PANEL_HEIGHT + 9, text,
                   disks->width - 2 * MAP_MARGIN, COLOUR_TEXT);
}

static struct area bar_area(const struct disks *disks)
{
    struct area list = list_area(disks);
    return (struct area){ list.width, list.y, SCROLLBAR_WIDTH, list.height };
}

static void draw(struct window *window, int width, int height)
{
    const struct disks *disks = (const struct disks *)window;
    fill(0, 0, width, height, COLOUR_FACE);
    for (int i = 0; i < BUTTON_COUNT; i++) {
        bool enabled = buttons[i].is_enabled(disks);
        button_draw(button_area(i), buttons[i].text, false, enabled && i == disks->pressed,
                    enabled);
    }
    draw_summary(disks);
    draw_map(disks);
    scrollbar_draw(&disks->bar, bar_area(disks));

    struct area list = list_area(disks);
    fill(list.x, list.y, list.width, list.height, COLOUR_PAPER);
    draw_sunken(list.x, list.y, list.width, list.height);
    draw_only((struct area){ list.x + 1, list.y + 1, list.width - 2, list.height - 2 });
    for (int i = disks->bar.position; i < disks->count; i++) {
        int y = list.y + 1 + (i - disks->bar.position) * ROW_HEIGHT;
        if (y >= list.y + list.height)
            break;
        draw_row(disks, i, y, list.width);
    }
}

/* --- Input ----------------------------------------------------------------- */

/* What a double click does. */
static void open_or_mount(struct window *window)
{
    if (can_open((struct disks *)window))
        open_disk(window);
    else if (((struct disks *)window)->selected >= 0 &&
             selected_entry((struct disks *)window)->is_free)
        ask_for_size(window);
    else
        mount_disk(window);
}

static void handle_key(struct window *window, const struct key *key)
{
    struct disks *disks = (struct disks *)window;
    int selected = disks->selected, page = disks->bar.visible;
    switch (key->code) {
    case KEY_ENTER:     open_or_mount(window); break;
    case KEY_DELETE:    ask_to_delete(window); break;
    case KEY_UP:        select_disk(disks, selected > 0 ? selected - 1 : 0); break;
    case KEY_DOWN:      select_disk(disks, selected + 1); break;
    case KEY_PAGE_UP:   select_disk(disks, selected > page ? selected - page : 0); break;
    case KEY_PAGE_DOWN: select_disk(disks, selected + page); break;
    case KEY_HOME:      select_disk(disks, 0); break;
    case KEY_END:       select_disk(disks, disks->count - 1); break;
    }
}

/* Let the buttons react to the pointer. Returns whether it is about them. */
static bool use_buttons(struct disks *disks, const struct pointer *pointer)
{
    int button = -1;
    for (int i = 0; i < BUTTON_COUNT && pointer->action != POINTER_LEFT; i++) {
        if (area_contains(button_area(i), pointer->x, pointer->y))
            button = i;
    }
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && is_left)
        disks->used = button;
    int pressed = pointer->held & BUTTON_LEFT && button == disks->used ? button : -1;
    if (pressed != disks->pressed)
        window_area_changed(&disks->window, (struct area){ 0, 0, disks->width, BUTTONS_HEIGHT });
    disks->pressed = pressed;
    if (pointer->action == POINTER_RELEASED && is_left && disks->used >= 0) {
        int used = disks->used;
        disks->used = -1;
        if (used == button && buttons[button].is_enabled(disks))
            buttons[button].action(&disks->window);
        return true;
    }
    return button >= 0 || disks->used >= 0;
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    struct disks *disks = (struct disks *)window;
    if ((!disks->bar.dragging && use_buttons(disks, pointer)) || pointer->action == POINTER_LEFT)
        return;
    int before = disks->bar.position;
    if (scrollbar_pointer(&disks->bar, bar_area(disks), pointer)) {
        if (disks->bar.position != before)
            window_changed(window);
        return;
    }
    if (pointer->action != POINTER_PRESSED)
        return;

    int index = part_at(disks, pointer->x, pointer->y);
    struct area list = list_area(disks);
    if (area_contains(list, pointer->x, pointer->y))
        index = disks->bar.position + (pointer->y - list.y - 1) / ROW_HEIGHT;
    if (index < 0 || index >= disks->count)
        return;
    bool again = index == disks->selected;
    select_disk(disks, index);
    if (pointer->button == BUTTON_RIGHT)
        open_menu(disks, pointer->x, pointer->y);
    else if (pointer->button == BUTTON_LEFT && pointer->twice && again)
        open_or_mount(window);
}

/* --- Windows --------------------------------------------------------------- */

static void resized(struct window *window, int width, int height)
{
    struct disks *disks = (struct disks *)window;
    disks->width = width;
    disks->height = height;
    update_bar(disks);
}

static void closed(struct window *window)
{
    struct disks *disks = (struct disks *)window;
    disks_window = NULL;
    free(disks->list);
    free(disks);
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .resized = resized,
    .closed = closed,
    .min_width = BUTTON_COUNT * (BUTTON_WIDTH + 6) + 6, /* the buttons have to fit */
    .min_height = BUTTONS_HEIGHT + 2 * ROW_HEIGHT + 2 + PANEL_HEIGHT,
};

static void open_window(void)
{
    struct disks *disks = malloc(sizeof(*disks));
    if (!disks) {
        dialog_error(NULL, "There is not enough memory for the window.");
        return;
    }
    memset(disks, 0, sizeof(*disks));
    disks_window = disks;
    disks->selected = disks->used = disks->pressed = -1;
    disks->width = 560;
    disks->height = BUTTONS_HEIGHT + 6 * ROW_HEIGHT + 2 + PANEL_HEIGHT;
    window_open(&disks->window, &type, disks->width, disks->height, "Disks", NULL);
    refresh(disks);
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        fdprintf(STDERR, "usage: disks\n");
        return 2;
    }
    gui_start("disks");
    open_window();
    gui_run(&(struct application){ .update = look_at_disks });
    return 0;
}
