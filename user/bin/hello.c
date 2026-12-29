#include <influx.h>

int main(int argc, char **argv)
{
    printf("Hello from process %d!", getpid());
    for (int i = 1; i < argc; i++)
        printf(" %s", argv[i]);
    printf("\n");
    return argc;
}
