#include <influx.h>

/* dmesg: show what the kernel has printed since the start. The desktop hides that. */

int main(void)
{
    char buffer[MAX_MESSAGE_TEXT];
    uint64_t position = 0;
    int count;
    while ((count = kernel_messages(&position, buffer, sizeof(buffer))) > 0) {
        int error = write_output(buffer, (size_t)count);
        if (error) {
            complain("dmesg", "output", error);
            return 1;
        }
    }
    if (count < 0)
        complain("dmesg", "messages", count);
    return count < 0 ? 1 : 0;
}
