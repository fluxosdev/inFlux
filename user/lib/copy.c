#include <copy.h>

/* As many directories stay open at a time; a process can only have 16 files. */
#define OPEN_LEVELS 8

/* These return false after reporting an error. */

static bool fail(const struct copier *copier, const char *subject, int error)
{
    complain(copier->program, subject, error);
    return false;
}

static bool is_same(const struct copier *copier, const struct file_status *source,
                    const struct file_status *target)
{
    if (source->id != target->id)
        return false;
    fdprintf(STDERR, "%s: %s and %s are the same file\n", copier->program, copier->source,
             copier->target);
    return true;
}

/* --- Files ----------------------------------------------------------------- */

static bool copy_contents(struct copier *copier, int from, int to)
{
    int64_t count;
    while ((count = read(from, copier->buffer, sizeof(copier->buffer))) > 0) {
        int error = write_all(to, copier->buffer, (size_t)count);
        if (error)
            return fail(copier, copier->target, error);
        if (copier->progress)
            copier->progress((size_t)count);
    }
    return count == 0 || fail(copier, copier->source, (int)count);
}

/* If `new` is set, there cannot be anything at the target, except for a file that was just
 * copied. That happens if the names only differ in upper and lower case, and the file system
 * makes no difference between them. */
static bool copy_file(struct copier *copier, const struct file_status *status, bool new)
{
    struct file_status target;
    if (stat(copier->target, &target) == 0) {
        if (new)
            return fail(copier, copier->target, EEXIST);
        /* Opening the target discards its contents, so make sure first that all is well. */
        if (is_same(copier, status, &target))
            return false;
    }
    int from = open(copier->source, O_RDONLY);
    if (from < 0)
        return fail(copier, copier->source, from);
    int to = open(copier->target, O_WRONLY | O_CREAT | O_TRUNC);
    if (to < 0) {
        close(from);
        return fail(copier, copier->target, to);
    }
    copier->changed = true;
    bool copied = copy_contents(copier, from, to);
    close(from);
    close(to);
    return copied;
}

/* --- Directories ----------------------------------------------------------- */

/* Begin with the directory that the paths lead to. */
static bool enter_directory(struct copier *copier, const struct file_status *status, bool new)
{
    if (copier->level_count > 0 && status->id == copier->target_id) {
        fdprintf(STDERR, "%s: %s: cannot copy a directory into itself\n", copier->program,
                 copier->source);
        return false;
    }
    struct file_status target;
    int error = mkdir(copier->target);
    bool created = !error;
    copier->changed |= created;
    if (error == -EEXIST && !new) {
        error = stat(copier->target, &target);
        if (!error && target.type != INODE_DIRECTORY)
            error = -ENOTDIR;
        if (!error && is_same(copier, status, &target))
            return false;
    } else if (!error) {
        error = stat(copier->target, &target);
    }
    if (error)
        return fail(copier, copier->target, error);
    if (copier->level_count == 0)
        copier->target_id = target.id;

    int fd = open(copier->source, O_RDONLY);
    if (fd < 0)
        return fail(copier, copier->source, fd);
    if (copier->level_count >= OPEN_LEVELS) {
        struct copy_level *outer = &copier->levels[copier->level_count - OPEN_LEVELS];
        if (outer->fd >= 0)
            close(outer->fd);
        outer->fd = -1;
    }
    copier->levels[copier->level_count++] = (struct copy_level){
        .fd = fd,
        .source_length = copier->source_length,
        .target_length = copier->target_length,
        .new = created,
    };
    return true;
}

/* Read the next entry of a directory. Returns 1, 0 at the end, or an error. */
static int read_entry(const struct copier *copier, struct copy_level *level,
                      struct directory_entry *entry)
{
    if (level->fd < 0) { /* continue where we were */
        level->fd = open(copier->source, O_RDONLY);
        if (level->fd < 0)
            return level->fd;
        for (unsigned i = 0; i < level->position; i++) {
            int result = read_directory(level->fd, entry);
            if (result != 1)
                return result;
        }
    }
    level->position++;
    return read_directory(level->fd, entry);
}

/* Cut the paths off after the directory of a level. */
static void go_back(struct copier *copier, const struct copy_level *level)
{
    copier->source_length = level->source_length;
    copier->target_length = level->target_length;
    copier->source[copier->source_length] = '\0';
    copier->target[copier->target_length] = '\0';
}

/* Add a name to a path. Returns whether there is enough room. */
static bool append(char *path, size_t *length, const char *name)
{
    size_t name_length = strlen(name);
    bool slash = *length > 0 && path[*length - 1] != '/';
    if (*length + slash + name_length >= PATH_MAX)
        return false;
    if (slash)
        path[(*length)++] = '/';
    memcpy(path + *length, name, name_length + 1);
    *length += name_length;
    return true;
}

/* Copy what is at the current paths. A directory is only entered. */
static bool copy_one(struct copier *copier, bool new)
{
    struct file_status status;
    int error = stat(copier->source, &status);
    if (!error && status.type == INODE_DIRECTORY && !copier->with_directories)
        error = -EISDIR;
    if (error)
        return fail(copier, copier->source, error);
    return status.type == INODE_DIRECTORY ? enter_directory(copier, &status, new)
                                          : copy_file(copier, &status, new);
}

/* Continue with the directory that was entered last. */
static bool copy_next(struct copier *copier)
{
    struct copy_level *level = &copier->levels[copier->level_count - 1];
    struct directory_entry entry;
    go_back(copier, level);
    int result = read_entry(copier, level, &entry);
    if (result != 1) {
        if (level->fd >= 0)
            close(level->fd);
        copier->level_count--;
        return result == 0 || fail(copier, copier->source, result);
    }
    /* One that is added in vain is cut off again next time. */
    if (!append(copier->source, &copier->source_length, entry.name) ||
        !append(copier->target, &copier->target_length, entry.name) ||
        copier->level_count == COPY_MAX_LEVELS) {
        go_back(copier, level);
        fdprintf(STDERR, "%s: %s: the path of something in there is too long\n",
                 copier->program, copier->source);
        return false;
    }
    return copy_one(copier, level->new);
}

bool copy(struct copier *copier, const char *source, const char *target)
{
    copier->source_length = copier->target_length = 0;
    copier->level_count = 0;
    copier->changed = false;
    if (!append(copier->source, &copier->source_length, source))
        return fail(copier, source, ENAMETOOLONG);
    if (!append(copier->target, &copier->target_length, target))
        return fail(copier, target, ENAMETOOLONG);

    bool copied = copy_one(copier, false);
    while (copier->level_count > 0 && (copied || !copier->stop_at_error))
        copied &= copy_next(copier);
    for (; copier->level_count > 0; copier->level_count--) {
        int fd = copier->levels[copier->level_count - 1].fd;
        if (fd >= 0)
            close(fd);
    }
    return copied;
}
