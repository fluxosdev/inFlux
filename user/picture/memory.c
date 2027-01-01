#include <picture_file.h>

void *memory_get(size_t size, bool is_optional)
{
    struct system_info info;
    if (system_info(&info) != 0)
        return NULL;
    uint64_t kept = info.total_memory / (is_optional ? 4 : 8);
    if (info.free_memory < kept || size > info.free_memory - kept)
        return NULL;
    return malloc(size);
}
