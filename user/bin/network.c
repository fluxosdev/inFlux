#include <gui.h>
#include <network.h>

/*
 * A window for the settings of the network: network
 *
 * It lists the network cards, and shows and changes where the selected one has its addresses from,
 * as ifconfig does. What is typed only has an effect after a click on "Apply". There is only one
 * such window.
 */

#define MARGIN        10
#define WIDTH         420
#define ROW_HEIGHT    42
#define MAX_ROWS      3 /* of the list that can be seen at the same time */
#define MAX_CARDS     10
#define OPTION_HEIGHT 24
#define FIELD_X       150
#define FIELD_WIDTH   150
#define FIELD_HEIGHT  24
#define FIELD_STEP    28
#define LINE_HEIGHT   18
#define BUTTON_WIDTH  84
#define BUTTON_HEIGHT 26

enum field {
    FIELD_ADDRESS,
    FIELD_MASK,
    FIELD_GATEWAY,
    FIELD_NAME_SERVER,
    FIELD_OTHER_SERVER,
    FIELD_COUNT,
};

static const char *const field_names[FIELD_COUNT] = {
    [FIELD_ADDRESS] = "Address:",
    [FIELD_MASK] = "Network mask:",
    [FIELD_GATEWAY] = "Gateway:",
    [FIELD_NAME_SERVER] = "Name server:",
    [FIELD_OTHER_SERVER] = "Second one:",
};

/* From the top. The fields are below the second one. */
static const struct {
    enum network_mode mode;
    const char *text;
} options[] = {
    { NETWORK_DHCP, "Get addresses from the network (DHCP)" },
    { NETWORK_MANUAL, "Use these addresses:" },
    { NETWORK_OFF, "Do not use this card" },
};

#define OPTION_COUNT ((int)(sizeof(options) / sizeof(options[0])))

enum { BUTTON_APPLY, BUTTON_REVERT, BUTTON_COUNT }; /* from the right */

static struct {
    struct window window;
    bool is_open;

    struct network_info cards[MAX_CARDS];
    int count, selected;  /* the latter is 0 if there are none */
    int wanted;           /* the card that the user is asked about */
    struct scrollbar bar; /* in rows */

    struct network_settings shown; /* what the fields have been filled with */
    enum network_mode mode;        /* what the user has chosen */
    struct text_field fields[FIELD_COUNT];
    int focus; /* a field */

    int used, pressed; /* buttons, or -1 */
} network;

/* --- Places ---------------------------------------------------------------- */

static int row_count(void)
{
    return network.count < 1 ? 1 : network.count > MAX_ROWS ? MAX_ROWS : network.count;
}

static struct area list_area(void)
{
    int bar_width = network.count > MAX_ROWS ? SCROLLBAR_WIDTH : 0;
    return (struct area){ 0, 0, WIDTH - bar_width, row_count() * ROW_HEIGHT + 2 };
}

static struct area bar_area(void)
{
    struct area list = list_area();
    return (struct area){ list.width, 0, WIDTH - list.width, list.height };
}

static struct area option_area(int option)
{
    int y = list_area().height + MARGIN + option * OPTION_HEIGHT;
    if (options[option].mode == NETWORK_OFF)
        y += FIELD_COUNT * FIELD_STEP + 4;
    return (struct area){ MARGIN, y, WIDTH - 2 * MARGIN, OPTION_HEIGHT };
}

static struct area field_area(int field)
{
    int y = list_area().height + MARGIN + 2 * OPTION_HEIGHT + field * FIELD_STEP;
    return (struct area){ FIELD_X, y, FIELD_WIDTH, FIELD_HEIGHT };
}

/* The top of the lines below the settings. */
static int details_y(void)
{
    struct area last = option_area(OPTION_COUNT - 1);
    return last.y + last.height + MARGIN;
}

static struct area button_area(int button)
{
    return (struct area){ WIDTH - MARGIN - (button + 1) * BUTTON_WIDTH - button * 8,
                          details_y() + 2 * LINE_HEIGHT + MARGIN, BUTTON_WIDTH, BUTTON_HEIGHT };
}

static int content_height(void)
{
    struct area button = button_area(0);
    return button.y + button.height + MARGIN;
}

/* --- The settings ---------------------------------------------------------- */

static const struct network_info *selected_card(void)
{
    return network.count > 0 ? &network.cards[network.selected] : NULL;
}

/* What is in a field with these settings. */
static void describe_field(const struct network_settings *settings, int field, char *text)
{
    const uint32_t addresses[FIELD_COUNT] = {
        [FIELD_ADDRESS] = settings->address,
        [FIELD_MASK] = settings->mask,
        [FIELD_GATEWAY] = settings->gateway,
        [FIELD_NAME_SERVER] = settings->name_servers[0],
        [FIELD_OTHER_SERVER] = settings->name_servers[1],
    };
    text[0] = '\0';
    if (addresses[field] != ADDRESS_ANY)
        format_address(text, addresses[field]);
}

/* Whether the user has changed something that has not been applied. */
static bool is_changed(void)
{
    if (network.count == 0)
        return false;
    if (network.mode != network.shown.mode)
        return true;
    for (int i = 0; i < FIELD_COUNT && network.mode == NETWORK_MANUAL; i++) {
        char text[ADDRESS_TEXT_SIZE];
        describe_field(&network.shown, i, text);
        if (strcmp(network.fields[i].text, text) != 0)
            return true;
    }
    return false;
}

static void set_focus(int field)
{
    network.focus = field;
    for (int i = 0; i < FIELD_COUNT; i++)
        network.fields[i].selected = false;
    network.fields[field].selected = true;
    network.fields[field].cursor = network.fields[field].length;
}

/* Fill the fields with what the selected card uses now. */
static void show_settings(void)
{
    if (network.count == 0)
        return;
    network.shown = selected_card()->settings;
    network.mode = network.shown.mode;
    for (int i = 0; i < FIELD_COUNT; i++) {
        char text[ADDRESS_TEXT_SIZE];
        describe_field(&network.shown, i, text);
        field_set(&network.fields[i], text);
    }
    set_focus(FIELD_ADDRESS);
    window_changed(&network.window);
}

/* Get all cards. Returns how many there are. */
static int read_cards(struct network_info cards[MAX_CARDS])
{
    static struct network_info info;
    int count = 0;
    memset(cards, 0, MAX_CARDS * sizeof(*cards)); /* also what is between the fields */
    for (unsigned i = 0; count < MAX_CARDS && network_info(i, &info) == 1; i++) {
        if (info.settings.address >> 24 != ADDRESS_LOOPBACK >> 24) /* that cannot be changed */
            memcpy(&cards[count++], &info, sizeof(info));
    }
    return count;
}

/* Look at the cards again. What the user is just changing stays as it is. No card ever goes away,
 * and there are no new ones. */
static void refresh(void)
{
    static struct network_info cards[MAX_CARDS];
    read_cards(cards);
    if (network.count == 0 || memcmp(cards, network.cards, sizeof(cards)) == 0)
        return;
    bool was_changed = is_changed();
    memcpy(network.cards, cards, sizeof(cards));
    if (!was_changed &&
        memcmp(&network.shown, &selected_card()->settings, sizeof(network.shown)) != 0)
        show_settings();
    window_changed(&network.window);
}

static void update(void)
{
    if (network.is_open)
        refresh();
}

static void complain_about(int field, const char *message)
{
    set_focus(field);
    window_changed(&network.window);
    dialog_error(&network.window, message);
}

/* A mask can also be given as the number of its bits. */
static bool parse_mask(const char *text, uint32_t *mask)
{
    uint32_t bits;
    if (parse_number(text[0] == '/' ? text + 1 : text, 32, &bits)) {
        *mask = bits > 0 ? 0xFFFFFFFFu << (32 - bits) : 0;
        return bits > 0;
    }
    return parse_address(text, mask) && *mask != 0 && (~*mask & (~*mask + 1)) == 0;
}

/* Read what has been typed. If something is wrong, the user is told. */
static bool read_fields(struct network_settings *settings)
{
    if (!parse_address(network.fields[FIELD_ADDRESS].text, &settings->address)) {
        complain_about(FIELD_ADDRESS, "The address has to consist of four numbers up to 255, such "
                                      "as 192.168.1.20.");
        return false;
    }
    if (!parse_mask(network.fields[FIELD_MASK].text, &settings->mask)) {
        complain_about(FIELD_MASK, "The network mask has to be like 255.255.255.0, or a number of "
                                   "bits, such as 24.");
        return false;
    }
    uint32_t *const others[FIELD_COUNT] = {
        [FIELD_GATEWAY] = &settings->gateway,
        [FIELD_NAME_SERVER] = &settings->name_servers[0],
        [FIELD_OTHER_SERVER] = &settings->name_servers[1],
    };
    for (int i = FIELD_GATEWAY; i < FIELD_COUNT; i++) {
        const char *text = network.fields[i].text;
        if (text[0] && !parse_address(text, others[i])) {
            complain_about(i, "This has to be an address, such as 192.168.1.1, or empty if there "
                              "is none.");
            return false;
        }
    }
    if (settings->gateway != ADDRESS_ANY &&
        (settings->gateway & settings->mask) != (settings->address & settings->mask)) {
        complain_about(FIELD_GATEWAY, "The gateway has to be on the same network as the address, "
                                      "as the network mask tells.");
        return false;
    }
    return true;
}

static void apply(void)
{
    if (!is_changed())
        return;
    struct network_settings settings = { .mode = network.mode };
    if (network.mode == NETWORK_MANUAL && !read_fields(&settings))
        return;
    int error = configure_network(selected_card()->name, &settings);
    if (error == -EINVAL) {
        complain_about(FIELD_ADDRESS, "No computer can have this address on this network, or "
                                      "another card has it already.");
        return;
    }
    if (error) {
        char message[128];
        snprintf(message, sizeof(message), "The settings of %s cannot be changed: %s.",
                 selected_card()->name, error_text(error));
        dialog_error(&network.window, message);
        return;
    }
    refresh();
    show_settings();
}

static void select_card(int index)
{
    network.selected = index;
    if (index < network.bar.position)
        scrollbar_move(&network.bar, index);
    else if (index >= network.bar.position + network.bar.visible)
        scrollbar_move(&network.bar, index - network.bar.visible + 1);
    show_settings();
}

static void select_wanted(struct window *window, const char *input)
{
    (void)window, (void)input;
    select_card(network.wanted);
}

/* The changes belong to one card, so they would be lost. */
static void ask_to_select(int index)
{
    if (index == network.selected || index >= network.count)
        return;
    network.wanted = index;
    if (!is_changed()) {
        select_card(index);
        return;
    }
    char message[128];
    snprintf(message, sizeof(message), "The changes for %s have not been applied. Discard them?",
             selected_card()->name);
    dialog_ask(&network.window, "Network", message, NULL, "Discard", select_wanted);
}

/* --- Drawing --------------------------------------------------------------- */

static void draw_line(const struct font *font, int x, int y, const char *text, int width,
                      uint32_t colour)
{
    char shown[128];
    shorten_text(font, text, width, shown, sizeof(shown));
    draw_text(font, x, y, shown, strlen(shown), colour);
}

static void draw_card(int index, int y, int width)
{
    const struct network_info *card = &network.cards[index];
    const struct network_settings *settings = &card->settings;
    bool selected = index == network.selected;
    uint32_t colour = selected ? COLOUR_SELECTED : COLOUR_TEXT;
    char text[64], address[ADDRESS_TEXT_SIZE];
    if (selected)
        fill(1, y, width - 2, ROW_HEIGHT, COLOUR_SELECTION);
    draw_icon(ICON_NETWORK, ICON_LARGE, 8, y + (ROW_HEIGHT - 32) / 2,
              settings->mode != NETWORK_OFF);

    int x = 50, name_width = text_width(&font_bold, card->name, strlen(card->name));
    draw_text(&font_bold, x, y + 5, card->name, strlen(card->name), colour);
    draw_line(&font_regular, x + name_width + 10, y + 5, card->model, width - x - name_width - 20,
              colour);
    if (settings->mode == NETWORK_OFF)
        snprintf(text, sizeof(text), "Off");
    else if (card->speed == 0)
        snprintf(text, sizeof(text), "No cable");
    else if (settings->address == ADDRESS_ANY)
        snprintf(text, sizeof(text), "Looking for an address...");
    else
        snprintf(text, sizeof(text), "%s, %s", format_address(address, settings->address),
                 settings->mode == NETWORK_DHCP ? "from the network" : "chosen by hand");
    draw_line(&font_regular, x, y + 21, text, width - x - 10, colour);
}

static void draw_list(void)
{
    struct area list = list_area(), before = drawn_area();
    if (network.count > MAX_ROWS)
        scrollbar_draw(&network.bar, bar_area());
    fill(list.x, list.y, list.width, list.height, COLOUR_PAPER);
    draw_sunken(list.x, list.y, list.width, list.height);
    draw_only((struct area){ list.x + 1, list.y + 1, list.width - 2, list.height - 2 });
    for (int i = 0; i < network.bar.visible && network.bar.position + i < network.count; i++)
        draw_card(network.bar.position + i, 1 + i * ROW_HEIGHT, list.width);
    if (network.count == 0)
        draw_line(&font_regular, 14, 14, "There is no network card.", list.width, COLOUR_TEXT);
    set_drawn_area(before);
}

static void draw_field(int field)
{
    struct area area = field_area(field);
    bool enabled = network.count > 0 && network.mode == NETWORK_MANUAL;
    uint32_t colour = enabled ? COLOUR_TEXT : COLOUR_SHADE;
    const char *name = field_names[field], *text = network.fields[field].text;
    draw_text(&font_regular, MARGIN + 20, area.y + 5, name, strlen(name), colour);
    if (enabled) {
        field_draw(&network.fields[field], area, field == network.focus);
        return;
    }
    draw_sunken(area.x, area.y, area.width, area.height);
    draw_text(&font_regular, area.x + 5, area.y + 4, text, strlen(text), colour);
}

static void draw_details(void)
{
    const struct network_info *card = selected_card();
    if (!card)
        return;
    const uint8_t *hardware = card->hardware_address;
    char text[128], received[24], sent[24];
    snprintf(text, sizeof(text), "Hardware address: %02x:%02x:%02x:%02x:%02x:%02x", hardware[0],
             hardware[1], hardware[2], hardware[3], hardware[4], hardware[5]);
    draw_line(&font_regular, MARGIN, details_y(), text, WIDTH - 2 * MARGIN, COLOUR_TEXT);
    format_size(received, sizeof(received), card->received_bytes);
    format_size(sent, sizeof(sent), card->sent_bytes);
    snprintf(text, sizeof(text), "Received: %s     Sent: %s     Errors: %lu", received, sent,
             card->errors);
    draw_line(&font_regular, MARGIN, details_y() + LINE_HEIGHT, text, WIDTH - 2 * MARGIN,
              COLOUR_TEXT);
}

static void draw(struct window *window, int width, int height)
{
    (void)window;
    static const char *const names[BUTTON_COUNT] = { "Apply", "Revert" };
    bool enabled = is_changed();
    fill(0, 0, width, height, COLOUR_FACE);
    draw_list();
    for (int i = 0; i < OPTION_COUNT; i++) {
        struct area area = option_area(i);
        option_draw(area.x, area.y, options[i].text,
                    network.count > 0 && network.mode == options[i].mode, network.count > 0);
    }
    for (int i = 0; i < FIELD_COUNT; i++)
        draw_field(i);
    draw_details();
    for (int i = 0; i < BUTTON_COUNT; i++)
        button_draw(button_area(i), names[i], i == BUTTON_APPLY, enabled && i == network.pressed,
                    enabled);
}

/* --- Input ----------------------------------------------------------------- */

static void choose_mode(enum network_mode mode)
{
    network.mode = mode;
    if (mode == NETWORK_MANUAL)
        set_focus(network.focus);
    window_changed(&network.window);
}

static void handle_key(struct window *window, const struct key *key)
{
    bool can_type = network.count > 0 && network.mode == NETWORK_MANUAL;
    switch (key->code) {
    case KEY_ENTER:
        apply();
        return;
    case KEY_ESCAPE:
        show_settings();
        return;
    case '\t':
    case KEY_DOWN:
    case KEY_UP:
        if (can_type)
            set_focus((network.focus + (key->code == KEY_UP ? FIELD_COUNT - 1 : 1)) % FIELD_COUNT);
        break;
    default:
        if (can_type)
            field_key(&network.fields[network.focus], key);
    }
    window_changed(window);
}

/* Let the buttons react to the pointer. Returns whether it is about them. */
static bool use_buttons(const struct pointer *pointer)
{
    int button = -1;
    for (int i = 0; i < BUTTON_COUNT && pointer->action != POINTER_LEFT; i++) {
        if (area_contains(button_area(i), pointer->x, pointer->y))
            button = i;
    }
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && is_left)
        network.used = button;
    int pressed = pointer->held & BUTTON_LEFT && button == network.used ? button : -1;
    if (pressed != network.pressed)
        window_changed(&network.window);
    network.pressed = pressed;
    if (pointer->action == POINTER_RELEASED && is_left && network.used >= 0) {
        int used = network.used;
        network.used = -1;
        if (used == button && button == BUTTON_APPLY)
            apply();
        else if (used == button)
            show_settings();
        return true;
    }
    return button >= 0 || network.used >= 0;
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    if (!network.bar.dragging && use_buttons(pointer))
        return;
    if (network.count == 0 || pointer->action == POINTER_LEFT)
        return;
    int before = network.bar.position;
    if (network.count > MAX_ROWS && scrollbar_pointer(&network.bar, bar_area(), pointer)) {
        if (network.bar.position != before)
            window_changed(window);
        return;
    }
    if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT)
        return;
    if (area_contains(list_area(), pointer->x, pointer->y)) {
        ask_to_select(network.bar.position + (pointer->y - 1) / ROW_HEIGHT);
        return;
    }
    for (int i = 0; i < OPTION_COUNT; i++) {
        if (area_contains(option_area(i), pointer->x, pointer->y))
            choose_mode(options[i].mode);
    }
    for (int i = 0; i < FIELD_COUNT; i++) {
        struct area area = field_area(i);
        if (!area_contains(area, pointer->x, pointer->y))
            continue;
        if (network.mode != NETWORK_MANUAL || network.focus != i) {
            network.focus = i;
            choose_mode(NETWORK_MANUAL);
        }
        field_pointer(&network.fields[i], area, pointer);
        window_changed(window);
    }
}

/* --- The window ------------------------------------------------------------ */

static void closed(struct window *window)
{
    (void)window;
    network.is_open = false;
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .closed = closed,
};

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        fdprintf(STDERR, "usage: network\n");
        return 2;
    }
    gui_start("network");
    if (show_window("network"))
        return 0;
    network.used = network.pressed = -1;
    network.is_open = true;
    network.count = network.bar.total = read_cards(network.cards);
    network.bar.visible = row_count();
    window_open(&network.window, &type, WIDTH, content_height(), "Network", NULL);
    window_set_identity(&network.window, "network");
    show_settings();
    gui_run(&(struct application){ .update = update });
    return 0;
}
