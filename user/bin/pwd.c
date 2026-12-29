#include <influx.h>

int main(void)
{
    char path[PATH_MAX];
    int length = getcwd(path, sizeof(path));
    if (length < 0) {
        complain("pwd", "working directory", length);
        return 1;
    }
    printf("%s\n", path);
    return 0;
}
