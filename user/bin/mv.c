#include <copy.h>

/* mv source... target: rename or move, into the target if that is a directory. */

/* When replacing a file on another volume, finish the copy before touching the
 * old file. Reserve a directory so two moves cannot use the same temporary file. */
static int replace_file(struct copier *copier, const char *source, const char *target, bool *reported)
{
    char temporary[PATH_MAX];
    int prefix = (int)(base_name(target) - target);
    int length, error;
    for (int i = 0;; i++) {
        length = snprintf(temporary, sizeof(temporary), "%.*s.mv-%d-%d", prefix, target, getpid(), i);
        if (length + 2 >= PATH_MAX)
            return -ENAMETOOLONG;
        error = mkdir(temporary);
        if (!error)
            break;
        if (error != -EEXIST || i == 99)
            return error;
    }
    strcpy(temporary + length, "/f");
    if (copy(copier, source, temporary)) {
        error = rename(temporary, target);
    } else {
        *reported = true;
        error = -EIO;
    }
    if (error && copier->changed)
        remove(temporary);
    temporary[length] = '\0';
    int cleanup = remove(temporary);
    if (error || cleanup)
        return error ? error : cleanup;
    return remove(source);
}

/* Returns 0 or an error. If it was reported already, `reported` is set as well. */
static int move(const char *source, const char *target, bool *reported)
{
    static struct copier copier = {
        .program = "mv", .with_directories = true, .stop_at_error = true,
    };
    int error = rename(source, target);
    if (error != -EXDEV)
        return error;

    /* It has to be copied to the other file system. As with rename(), a directory can only take
     * the place of an empty one, and nothing else can take the place of a directory. */
    struct file_status from, to;
    error = stat(source, &from);
    if (error)
        return error;
    bool is_directory = from.type == INODE_DIRECTORY, replaced = false;
    if (stat(target, &to) == 0) {
        if (is_directory && to.type != INODE_DIRECTORY)
            return -ENOTDIR;
        if (!is_directory && to.type == INODE_DIRECTORY)
            return -EISDIR;
        if (!is_directory)
            return replace_file(&copier, source, target, reported);
        error = remove(target);
        if (error)
            return error;
        replaced = true;
    }
    if (!copy(&copier, source, target)) {
        if (copier.changed)
            remove_tree(target); /* it is incomplete, and the source still there */
        if (replaced)
            mkdir(target);
        *reported = true;
        return -EIO;
    }
    return remove_tree(source);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fdprintf(STDERR, "usage: mv source... target\n");
        return 2;
    }
    const char *target = argv[argc - 1];
    struct file_status status;
    if (argc > 3 && (stat(target, &status) != 0 || status.type != INODE_DIRECTORY)) {
        complain("mv", target, ENOTDIR);
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc - 1; i++) {
        char buffer[PATH_MAX];
        const char *path = path_in_directory(argv[i], target, buffer);
        bool reported = false;
        int error = path ? move(argv[i], path, &reported) : -ENAMETOOLONG;
        if (error && !reported)
            fdprintf(STDERR, "mv: %s to %s: %s\n", argv[i], path ? path : target,
                     error_text(error));
        if (error)
            result = 1;
    }
    return result;
}
