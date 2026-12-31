#include <network.h>

/*
 * ifconfig [interface [dhcp | off | address/bits [gateway address] [dns address [address]]]]
 *
 * Show the network interfaces, or change the settings of one: have a server on the network choose
 * them, use none, or use the given ones. The bits are how many are the same for all computers on the
 * local network, such as 24 for the mask 255.255.255.0.
 */

static int show_usage(void)
{
    fdprintf(STDERR, "usage: ifconfig [interface]\n"
                     "       ifconfig interface dhcp\n"
                     "       ifconfig interface off\n"
                     "       ifconfig interface address/bits [gateway address] [dns address "
                     "[address]]\n");
    return 2;
}

static void show(const struct network_info *info)
{
    static const char *const modes[] = {
        [NETWORK_OFF] = "off", [NETWORK_MANUAL] = "manual", [NETWORK_DHCP] = "DHCP",
    };
    const struct network_settings *settings = &info->settings;
    const uint8_t *hardware = info->hardware_address;
    char address[ADDRESS_TEXT_SIZE], received[24], sent[24];
    printf("%-6s %s", info->name, info->model);
    static const uint8_t none[HARDWARE_ADDRESS_SIZE];
    if (memcmp(hardware, none, sizeof(none)) != 0)
        printf(", %02x:%02x:%02x:%02x:%02x:%02x", hardware[0], hardware[1], hardware[2],
               hardware[3], hardware[4], hardware[5]);
    if (info->speed == 0)
        printf(", no cable");
    else if (info->speed != SPEED_UNKNOWN)
        printf(", %u Mbit/s", info->speed);
    printf(", packets up to %u bytes\n", info->mtu);

    if (settings->address != ADDRESS_ANY) {
        int bits = 0;
        while (bits < 32 && settings->mask << bits)
            bits++;
        printf("       address %s/%d", format_address(address, settings->address), bits);
        if (settings->gateway != ADDRESS_ANY)
            printf(", gateway %s", format_address(address, settings->gateway));
        for (int i = 0; i < NAME_SERVERS; i++) {
            if (settings->name_servers[i] != ADDRESS_ANY)
                printf("%s %s", i == 0 ? ", dns" : "",
                       format_address(address, settings->name_servers[i]));
        }
        printf(" (%s)\n", modes[settings->mode]);
    } else {
        printf("       no address%s\n",
               settings->mode == NETWORK_DHCP ? " yet, asking for one (DHCP)" : " (off)");
    }
    format_size(received, sizeof(received), info->received_bytes);
    format_size(sent, sizeof(sent), info->sent_bytes);
    printf("       received %lu packets, %s; sent %lu packets, %s; %lu errors\n",
           info->received_packets, received, info->sent_packets, sent, info->errors);
}

/* Show one interface, or all of them if there is no name. */
static int show_all(const char *name)
{
    struct network_info info;
    bool found = false;
    int result;
    for (unsigned i = 0; (result = network_info(i, &info)) == 1; i++) {
        if (name && strcmp(info.name, name) != 0)
            continue;
        show(&info);
        found = true;
    }
    if (result == 0 && !found)
        fdprintf(STDERR, "ifconfig: %s: no such interface\n", name);
    else if (result < 0)
        complain("ifconfig", "interfaces", result);
    return result == 0 && found ? 0 : 1;
}

/* Read something like 10.0.2.15/24. */
static bool parse_address_and_mask(const char *text, struct network_settings *settings)
{
    char address[ADDRESS_TEXT_SIZE];
    size_t length = 0;
    while (text[length] && text[length] != '/')
        length++;
    uint32_t bits;
    if (length >= sizeof(address) || !text[length] || !parse_number(text + length + 1, 32, &bits) ||
        bits == 0)
        return false;
    memcpy(address, text, length);
    address[length] = '\0';
    settings->mask = 0xFFFFFFFFu << (32 - bits);
    return parse_address(address, &settings->address);
}

/* Read the arguments after the name of the interface. */
static bool parse_settings(char *const argv[], struct network_settings *settings)
{
    *settings = (struct network_settings){ .mode = NETWORK_MANUAL };
    if (strcmp(argv[0], "dhcp") == 0 || strcmp(argv[0], "off") == 0) {
        settings->mode = argv[0][0] == 'd' ? NETWORK_DHCP : NETWORK_OFF;
        return !argv[1];
    }
    if (!parse_address_and_mask(*argv++, settings))
        return false;
    if (*argv && strcmp(*argv, "gateway") == 0) {
        if (!argv[1] || !parse_address(argv[1], &settings->gateway))
            return false;
        argv += 2;
    }
    if (*argv && strcmp(*argv, "dns") == 0) {
        if (!*++argv)
            return false;
        for (int i = 0; i < NAME_SERVERS && *argv; i++) {
            if (!parse_address(*argv++, &settings->name_servers[i]))
                return false;
        }
    }
    return !*argv;
}

int main(int argc, char **argv)
{
    if (argc <= 2)
        return show_all(argv[1]);
    struct network_settings settings;
    if (!parse_settings(argv + 2, &settings))
        return show_usage();
    int error = configure_network(argv[1], &settings);
    if (error == -ENODEV)
        fdprintf(STDERR, "ifconfig: %s: no such interface\n", argv[1]);
    else if (error == -EINVAL)
        fdprintf(STDERR, "ifconfig: %s: these addresses are not possible\n", argv[1]);
    else if (error)
        complain("ifconfig", argv[1], error);
    return error ? 1 : 0;
}
