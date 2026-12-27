/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/* The serial console. `help` lists the commands. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "controller.h"
#include "esp_check.h"
#include "esp_console.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "store.h"
#include "zwave.h"

/* The original CC polls every FT once in 4 minutes. If it is on, it is heard
 * within this time. */
#define CC_SILENT_US    (5 * 60 * 1000000LL)

/* ---- helpers ------------------------------------------------------------ */

/* "21.50", or "-" for a value that isn't known. */
static const char *temp(char buf[12], int v, bool known)
{
    if (!known) {
        return "-";
    }
    snprintf(buf, 12, "%s%d.%02d", v < 0 ? "-" : "", abs(v) / 100, abs(v) % 100);
    return buf;
}

static const char *age(char buf[16], int64_t t_us)
{
    if (!t_us) {
        return "never";
    }
    int s = (int)((esp_timer_get_time() - t_us) / 1000000);
    if (s < 120) {
        snprintf(buf, 16, "%d s", s);
    } else if (s < 7200) {
        snprintf(buf, 16, "%d min", s / 60);
    } else {
        snprintf(buf, 16, "%d h", s / 3600);
    }
    return buf;
}

/* Degrees to 1/100 C, within what the devices take. False if it isn't that. */
static bool parse_temp(const char *s, int16_t *out)
{
    char *end;
    float v = strtof(s, &end);
    if (end == s || *end || !(v >= 7.0f && v <= 35.0f)) {
        return false;
    }
    *out = (int16_t)lroundf(v * 100);
    return true;
}

/* A node number, 0 allowed if `none`. -1 if it isn't one. */
static int parse_node(const char *s, bool none)
{
    char *end;
    long v = strtol(s, &end, 10);
    return end != s && !*end && ((v >= 2 && v <= ZW_NODE_MAX) || (none && v == 0)) ? (int)v : -1;
}

/* A room by its number in `rooms`, from 1. -1 if there is none. */
static int parse_room(const char *s)
{
    char *end;
    long v = strtol(s, &end, 10);
    store_t *st = store_lock();
    int n = st->n_rooms;
    store_unlock(false);
    return end != s && !*end && v >= 1 && v <= n ? (int)v - 1 : -1;
}

static void restart(void)
{
    store_save();
    printf("restarting\n");
    fflush(stdout);
    esp_restart();
}

/* ---- what is known ------------------------------------------------------ */

static int cmd_status(int argc, char **argv)
{
    (void)argc; (void)argv;
    char a[16];
    radio_status_t r;
    radio_get_status(&r);
    store_t *st = store_lock();
    uint32_t home = st->home;
    bool key = st->key_ok;
    int rooms = st->n_rooms;
    store_unlock(false);

    printf("mode      %s\n", app_is_controller() ? "controller" : "sniffer: listening only");
    if (!r.present) {
        printf("radio     NOT FOUND: check the wiring and the pins\n");
    } else {
        printf("radio     CC1101 version %02x, transmit %s, strongest signal in 10 s %d dBm\n",
               r.version, r.tx_enabled ? (r.async_ok ? "on (asynchronous)" : "on (5x)") : "off",
               r.rssi_peak_dbm);
        printf("frames    %lu good, %lu damaged, %lu sent, %lu send errors\n",
               (unsigned long)r.frames_ok, (unsigned long)r.frames_bad,
               (unsigned long)r.tx_frames, (unsigned long)r.tx_errors);
    }
    if (home) {
        printf("home ID   %08lX\n", (unsigned long)home);
    } else {
        printf("home ID   not known\n");
    }
    printf("key       %s\n", key ? "known and proven" : "not known");
    printf("rooms     %d\n", rooms);
    if (app_is_controller()) {
        ctl_info_t c;
        zw_counts_t z;
        ctl_get_info(&c);
        zw_get_counts(&z);
        printf("controller  %s\n", ctl_phase_name(c.phase));
        printf("  %lu cycles, %lu FT requests, %lu without an answer\n", (unsigned long)c.cycles,
               (unsigned long)c.polls, (unsigned long)c.polls_missed);
        printf("  %lu RS calls answered, %lu not\n", (unsigned long)c.answers,
               (unsigned long)c.unanswered);
        printf("  link: %lu sends, %lu not delivered, %lu copies on air\n",
               (unsigned long)z.tx_sends, (unsigned long)z.tx_lost, (unsigned long)z.tx_copies);
    } else {
        sniff_t *s = sniff_app_lock();
        printf("original CC last heard  %s%s\n", age(a, s->cc_us), s->cc_us ? " ago" : "");
        sniff_app_unlock();
    }
    return 0;
}

static bool in_a_room(const store_t *st, uint8_t node)
{
    for (int i = 0; i < st->n_rooms; i++) {
        if (st->rooms[i].ft == node || st->rooms[i].rs == node) {
            return true;
        }
    }
    return false;
}

static bool need_sniffer(void)
{
    if (app_is_controller()) {
        printf("only when listening: `mode sniff`\n");
        return false;
    }
    return true;
}

static int cmd_sniff(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (!need_sniffer()) {
        return 1;
    }
    sniff_t *s = sniff_app_lock();
    store_t *st = store_lock();
    int ft = 0, rs = 0, loose = 0;
    for (int i = 0; i < SNIFF_NODES; i++) {
        const sniff_node_t *n = &s->nodes[i];
        if (n->id && !n->replaced_by) {
            ft += n->kind == SNIFF_FT;
            rs += n->kind == SNIFF_RS;
        }
    }

    printf("1. home ID       ");
    if (!s->home) {
        printf("not known yet. It takes a few frames, so a few minutes near the CC\n");
        for (int i = 0; i < SNIFF_HOMES; i++) {
            const sniff_home_t *h = &s->homes[i];
            if (h->frames) {
                printf("                 %08lX: %lu frames, %lu DEVIlink\n",
                       (unsigned long)h->home, (unsigned long)h->frames,
                       (unsigned long)h->devilink);
            }
        }
    } else {
        printf("%08lX\n", (unsigned long)s->home);
        if (s->other_home) {
            printf("                 ANOTHER DEVIlink network is in range: %08lX.\n"
                   "                 Choose yours: `home %08lX` or `home %08lX`\n",
                   (unsigned long)s->other_home, (unsigned long)s->home,
                   (unsigned long)s->other_home);
        }
    }

    printf("2. network key   ");
    switch (sniff_key_state(s)) {
    case SNIFF_KEY_PROVEN:
        printf("known and proven (`key` shows it)\n");
        break;
    case SNIFF_KEY_CHECKING:
        printf("being checked against the frames that follow\n");
        break;
    default:
        printf("not known. The CC sends it only when a device is added: on the\n"
               "                 original CC, remove one device and add it again, with this\n"
               "                 board near the CC\n");
        break;
    }

    printf("3. devices       %d FT, %d RS (`nodes`). FTs show within minutes, an RS when it\n"
           "                 calls, which can take 40 minutes; pressing its button helps\n",
           ft, rs);

    printf("4. rooms         %d (`rooms`)\n", st->n_rooms);
    for (int i = 0; i < SNIFF_NODES; i++) {
        const sniff_node_t *n = &s->nodes[i];
        if (!n->id || n->replaced_by || n->kind != SNIFF_RS || in_a_room(st, n->id)) {
            continue;
        }
        sniff_match_t m;
        const sniff_node_t *b = sniff_best_match(s, n->id, &m);
        printf("                 RS %u: room not known", n->id);
        if (b) {
            printf(", most like FT %u (%u of %u floor temperatures agree)", b->id, m.hits,
                   m.hits + m.misses);
        }
        printf("\n");
        loose++;
    }
    if (loose) {
        printf("                 This takes some hours by itself. Quicker: at the RS, change the\n"
               "                 setpoint by 3 C or more, wait 10 s, and change it back\n");
    }
    for (int i = 0; i < SNIFF_NODES; i++) {
        const sniff_node_t *n = &s->nodes[i];
        if (n->id && n->kind == SNIFF_FT && !in_a_room(st, n->id)) {
            printf("                 FT %u: room not known\n", n->id);
        }
    }

    printf("5. settings      ");
    int unheard = 0;
    for (int i = 0; i < SNIFF_NODES; i++) {
        const sniff_node_t *n = &s->nodes[i];
        if (n->id && n->kind == SNIFF_RS && !n->replaced_by && !n->setpoint) {
            printf(unheard++ ? ", %u" : "setpoint not heard since start: RS %u", n->id);
        }
    }
    printf("%s\n", unheard ? ".\n                 Press a button at the RS to hear it (needs the key)"
                           : rs ? "all heard" : "-");
    printf("\nframes: %lu good, %lu repaired, %lu damaged; MAC %lu good, %lu bad\n",
           (unsigned long)s->good, (unsigned long)s->repaired, (unsigned long)s->bad,
           (unsigned long)s->mac_ok, (unsigned long)s->mac_bad);
    store_unlock(false);
    sniff_app_unlock();
    return 0;
}

static int cmd_nodes(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (!need_sniffer()) {
        return 1;
    }
    static const char *kind[] = { "?", "FT", "RS" };
    char a[16], t[12];
    sniff_t *s = sniff_app_lock();
    printf("node  kind  id    room with  temp C  dBm   heard\n");
    for (int id = 2; id <= ZW_NODE_MAX; id++) {
        const sniff_node_t *n = sniff_find(s, (uint8_t)id);
        if (!n) {
            continue;
        }
        char flag[8] = "-", with[12] = "-", rssi[8] = "-";
        if (n->kind == SNIFF_RS && n->flag_seen) {
            snprintf(flag, sizeof(flag), "%02x", n->flag);
        }
        if (n->partner) {
            snprintf(with, sizeof(with), "FT %u", n->partner);
        }
        if (n->rssi) {
            snprintf(rssi, sizeof(rssi), "%d", n->rssi);
        }
        printf("%-5d %-5s %-5s %-10s %-7s %-5s %s", id, kind[n->kind], flag, with,
               temp(t, n->temp, n->temp != 0), rssi, age(a, n->last_us));
        if (n->replaced_by) {
            printf("  (added again as node %u)", n->replaced_by);
        }
        printf("\n");
    }
    printf("temp: the floor for an FT, the air for an RS. id: the RS's in the CC's table\n");
    sniff_app_unlock();
    return 0;
}

static void print_rooms(void)
{
    static ctl_room_t rooms[CTL_ROOMS_MAX];
    store_t *st = store_lock();
    int n = st->n_rooms;
    memcpy(rooms, st->rooms, sizeof(rooms));
    store_unlock(false);
    printf("no  name             FT   RS   heat  setpoint  limits         floor min");
    printf(app_is_controller() ? "  air    floor  demand  battery  heard FT / RS\n" : "\n");
    for (int i = 0; i < n; i++) {
        const ctl_room_t *r = &rooms[i];
        char a[12], b[12], c[12], d[12], e[16], f[16];
        printf("%-3d %-16s %-4u %-4u %-5s %-9s %5s-%-8s %-9s", i + 1, r->name, r->ft, r->rs,
               r->on ? "on" : "off", temp(a, r->setpoint, true), temp(b, r->min, true),
               temp(c, r->max, true), temp(d, r->floor_min, r->floor_min != 0));
        ctl_state_t s;
        if (app_is_controller() && ctl_get_room(i, NULL, &s)) {
            printf("  %-6s %-6s %-7u %-3u%%     %s / %s", temp(a, s.air, s.air_us != 0),
                   temp(b, s.floor, s.floor_us != 0), s.demand, s.battery, age(e, s.ft_us),
                   age(f, s.rs_us));
        }
        printf("\n");
    }
    if (!n) {
        printf("none yet\n");
    }
}

static int cmd_rooms(int argc, char **argv)
{
    (void)argc; (void)argv;
    print_rooms();
    return 0;
}

/* ---- entering things by hand -------------------------------------------- */

static int cmd_home(int argc, char **argv)
{
    if (argc < 2) {
        store_t *st = store_lock();
        uint32_t home = st->home;
        store_unlock(false);
        printf(home ? "%08lX\n" : "not known\n", (unsigned long)home);
        return 0;
    }
    char *end;
    unsigned long home = strtoul(argv[1], &end, 16);
    if (strlen(argv[1]) != 8 || *end || !home) {
        printf("usage: home <8 hex digits>\n");
        return 1;
    }
    if (!need_sniffer()) {
        return 1;
    }
    sniff_t *s = sniff_app_lock();
    sniff_set_home(s, (uint32_t)home);
    sniff_app_store(SNIFF_EV_HOME);
    sniff_app_unlock();
    return 0;
}

static int cmd_key(int argc, char **argv)
{
    uint8_t key[DL_KEY_LEN];
    if (argc < 2) {
        store_t *st = store_lock();
        bool ok = st->key_ok;
        memcpy(key, st->key, sizeof(key));
        store_unlock(false);
        if (!ok) {
            printf("not known\n");
            return 0;
        }
        for (int i = 0; i < DL_KEY_LEN; i++) {
            printf("%02X", key[i]);
        }
        printf("\nWhoever has this key can control the heating. Keep it to yourself.\n");
        return 0;
    }
    if (!dl_key_from_hex(argv[1], key)) {
        printf("usage: key <32 hex digits>\n");
        return 1;
    }
    if (!need_sniffer()) {
        return 1;
    }
    sniff_t *s = sniff_app_lock();
    uint32_t ev = sniff_set_key(s, key);
    sniff_app_store(ev);
    printf(ev & SNIFF_EV_KEY ? "proven on frames already heard\n"
                             : "taken; it counts once two frames have proven it\n");
    sniff_app_unlock();
    return 0;
}

static int cmd_room(int argc, char **argv)
{
    if (!need_sniffer()) {
        return 1;
    }
    if (argc == 5 && !strcmp(argv[1], "add")) {
        int ft = parse_node(argv[3], false), rs = parse_node(argv[4], true);
        if (ft < 0 || rs < 0 || ft == rs) {
            printf("the FT and the RS are node numbers, 2-%d; RS 0 = none\n", ZW_NODE_MAX);
            return 1;
        }
        store_t *st = store_lock();
        ctl_room_t *room = NULL;
        bool taken = false;
        for (int i = 0; i < st->n_rooms; i++) {
            bool same_ft = st->rooms[i].ft == ft, same_rs = rs && st->rooms[i].rs == rs;
            if (same_ft || same_rs) {
                taken |= room != NULL;
                room = &st->rooms[i];
            }
        }
        if (taken) {
            store_unlock(false);
            printf("FT %d and RS %d are in two rooms already: `room del` one first\n", ft, rs);
            return 1;
        }
        if (room) {                 /* known already: keep its settings */
            room->ft = (uint8_t)ft;
            room->rs = (uint8_t)rs;
            snprintf(room->name, sizeof(room->name), "%s", argv[2]);
        } else if (st->n_rooms < CTL_ROOMS_MAX) {
            room = &st->rooms[st->n_rooms++];
            ctl_room_defaults(room, argv[2], (uint8_t)ft, (uint8_t)rs);
        }
        if (room) {
            room->fixed_nodes = true;
        }
        store_unlock(room != NULL);
        print_rooms();
        return room ? 0 : 1;
    }
    if (argc == 3 && !strcmp(argv[1], "del")) {
        int i = parse_room(argv[2]);
        if (i < 0) {
            printf("no such room\n");
            return 1;
        }
        store_t *st = store_lock();
        memmove(&st->rooms[i], &st->rooms[i + 1], (st->n_rooms - i - 1) * sizeof(st->rooms[0]));
        st->n_rooms--;
        store_unlock(true);
        print_rooms();
        return 0;
    }
    printf("usage: room add <name> <FT node> <RS node, or 0>\n       room del <no>\n");
    return 1;
}

static int cmd_set(int argc, char **argv)
{
    static const char *usage =
        "usage: set <room no> on|off\n"
        "       set <room no> name <name>\n"
        "       set <room no> setpoint|min|max <7-35>\n"
        "       set <room no> floor <7-35>|off      keep the floor at least this warm\n";
    int i = argc >= 3 ? parse_room(argv[1]) : -1;
    if (i < 0) {
        printf("%s", argc >= 3 ? "no such room\n" : usage);
        return 1;
    }
    ctl_room_t r;
    if (app_is_controller()) {
        if (!ctl_get_room(i, &r, NULL)) {
            printf("the controller isn't running\n");
            return 1;
        }
    } else {
        store_t *st = store_lock();
        r = st->rooms[i];
        store_unlock(false);
    }
    const char *what = argv[2], *arg = argc == 4 ? argv[3] : NULL;
    int16_t v = 0;
    bool ok = true;
    if (argc == 3 && (!strcmp(what, "on") || !strcmp(what, "off"))) {
        r.on = !strcmp(what, "on");
    } else if (arg && !strcmp(what, "name")) {
        snprintf(r.name, sizeof(r.name), "%s", arg);
    } else if (arg && !strcmp(what, "floor") && !strcmp(arg, "off")) {
        r.floor_min = 0;
    } else if (arg && parse_temp(arg, &v)) {
        if (!strcmp(what, "setpoint")) {
            r.setpoint = ctl_clamp_setpoint(&r, v);
        } else if (!strcmp(what, "floor")) {
            r.floor_min = v;
        } else if (!strcmp(what, "min") && v < r.max) {
            r.min = v;
            r.setpoint = ctl_clamp_setpoint(&r, r.setpoint);
        } else if (!strcmp(what, "max") && v > r.min) {
            r.max = v;
            r.setpoint = ctl_clamp_setpoint(&r, r.setpoint);
        } else {
            ok = false;
        }
    } else {
        ok = false;
    }
    if (!ok) {
        printf("%s", usage);
        return 1;
    }
    r.fixed_settings |= strcmp(what, "name") != 0;
    store_t *st = store_lock();
    st->rooms[i] = r;
    store_unlock(true);
    if (app_is_controller() && ctl_set_room(i, &r) != ESP_OK) {
        printf("the controller didn't take it\n");
        return 1;
    }
    print_rooms();
    return 0;
}

/* ---- the mode ----------------------------------------------------------- */

/* Why controller mode can't be entered now, or NULL. */
static const char *cc_blocked(void)
{
#if !CONFIG_DEVILINK_TX_ALLOWED
    return "this image was built without transmit code (menuconfig, DEVIlink reference)";
#endif
    radio_status_t r;
    radio_get_status(&r);
    if (!r.present) {
        return "no radio was found";
    }
    store_t *st = store_lock();
    bool home = st->home != 0, key = st->key_ok, ft = false;
    for (int i = 0; i < st->n_rooms; i++) {
        ft |= st->rooms[i].ft != 0;
    }
    store_unlock(false);
    sniff_t *s = sniff_app_lock();
    bool two = s->other_home != 0, deaf = s->good == 0;
    int64_t now = esp_timer_get_time(), cc = s->cc_us;
    sniff_app_unlock();
    return !home ? "the home ID isn't known (`sniff`)" :
           two   ? "two DEVIlink networks are in range: choose yours with `home`" :
           !key  ? "the network key isn't known, or not proven yet (`sniff`)" :
           !ft   ? "no room is known (`sniff`, or `room add`)" :
           deaf  ? "nothing has been heard from this network since the start, so it can't tell "
                   "whether the original CC is off" :
           now < CC_SILENT_US
                 ? "it has to listen for 5 minutes first, to be sure the original CC is off" :
           cc && now - cc < CC_SILENT_US
                 ? "the original CC was heard in the last 5 minutes. Unplug it, wait 5 minutes "
                   "and try again" : NULL;
}

static int cmd_mode(int argc, char **argv)
{
    const char *to = argc >= 2 ? argv[1] : "";
    if (!strcmp(to, "sniff")) {
        if (!app_is_controller()) {
            printf("listening already\n");
            return 0;
        }
        store_t *st = store_lock();
        st->controller = false;
        store_unlock(true);
        restart();
    }
    if (strcmp(to, "cc")) {
        printf("%s\nusage: mode sniff | mode cc\n",
               app_is_controller() ? "controller" : "sniffer: listening only");
        return argc >= 2;
    }
    if (app_is_controller()) {
        ctl_info_t c;
        ctl_get_info(&c);
        if (c.phase != CTL_STOPPED) {
            printf("controller already\n");
            return 0;
        }
        restart();                  /* it listens again before it transmits */
    }
    const char *why = cc_blocked();
    if (why) {
        printf("not possible now: %s\n", why);
        return 1;
    }
    if (argc < 3 || strcmp(argv[2], "yes")) {
        print_rooms();
        store_t *st = store_lock();
        for (int i = 0; i < st->n_nodes; i++) {
            if (!in_a_room(st, st->nodes[i].id)) {
                printf("NOT IN ANY ROOM: %s %u%s\n", st->nodes[i].kind == SNIFF_FT ? "FT" : "RS",
                       st->nodes[i].id,
                       st->nodes[i].kind == SNIFF_FT ? ". It will get NO HEAT" : "");
            }
        }
        store_unlock(false);
        printf("\nThis board will now transmit and take over as the network's controller, node 1.\n"
               "It will do so again after every restart, until `mode sniff`.\n"
               "  - The original CC must be unplugged and stay so.\n"
               "  - Check the setpoints above: 21.00 stands where none was heard.\n"
               "If all is right, type: mode cc yes\n");
        return 0;
    }
    store_t *st = store_lock();
    st->controller = true;
    store_unlock(true);
    restart();
    return 0;
}

/* ---- the rest ----------------------------------------------------------- */

static int cmd_routes(int argc, char **argv)
{
    if (!app_is_controller()) {
        printf("only as controller\n");
        return 1;
    }
    if (argc == 2 && !strcmp(argv[1], "forget")) {
        zw_forget_routes(0);
        printf("they are learned again, or searched for, as frames go out\n");
        return 0;
    }
    zw_log_routes();
    return 0;
}

static int cmd_raw(int argc, char **argv)
{
    if (argc == 2 && (!strcmp(argv[1], "on") || !strcmp(argv[1], "off"))) {
        app_raw = !strcmp(argv[1], "on");
        return 0;
    }
    printf("usage: raw on|off\n");
    return 1;
}

static int cmd_erase(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "yes")) {
        printf("forgets the home ID, the key, all devices and rooms, and goes back to listening.\n"
               "If you are sure: erase yes\n");
        return 1;
    }
    store_erase();
    restart();
    return 0;
}

esp_err_t console_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    cfg.prompt = "devilink>";
    cfg.task_stack_size = 8192;
#if CONFIG_ESP_CONSOLE_UART_DEFAULT || CONFIG_ESP_CONSOLE_UART_CUSTOM
    esp_console_dev_uart_config_t dev = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_uart(&dev, &cfg, &repl), "console", "UART");
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t dev = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_usb_serial_jtag(&dev, &cfg, &repl), "console", "USB");
#elif CONFIG_ESP_CONSOLE_USB_CDC
    esp_console_dev_usb_cdc_config_t dev = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_usb_cdc(&dev, &cfg, &repl), "console", "CDC");
#else
#error "choose a console: menuconfig, Component config, ESP System Settings"
#endif

    static const esp_console_cmd_t cmds[] = {
        { .command = "status", .help = "Mode, radio and counters", .func = cmd_status },
        { .command = "sniff", .help = "What is known of the network, and what to do next",
          .func = cmd_sniff },
        { .command = "nodes", .help = "The devices heard", .func = cmd_nodes },
        { .command = "rooms", .help = "The rooms and their settings", .func = cmd_rooms },
        { .command = "home", .help = "Show or enter the home ID", .hint = "[8 hex digits]",
          .func = cmd_home },
        { .command = "key", .help = "Show or enter the network key", .hint = "[32 hex digits]",
          .func = cmd_key },
        { .command = "room", .help = "Enter or remove a room by hand",
          .hint = "add <name> <FT> <RS> | del <no>", .func = cmd_room },
        { .command = "set", .help = "Change a room's settings",
          .hint = "<room no> on|off|name|setpoint|min|max|floor [value]", .func = cmd_set },
        { .command = "mode", .help = "Listen only, or act as the controller",
          .hint = "sniff | cc", .func = cmd_mode },
        { .command = "routes", .help = "The learned routes (controller mode)",
          .hint = "[forget]", .func = cmd_routes },
        { .command = "raw", .help = "Print every frame, decoded", .hint = "on|off",
          .func = cmd_raw },
        { .command = "erase", .help = "Forget everything", .func = cmd_erase },
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&cmds[i]), "console", "%s", cmds[i].command);
    }
    return esp_console_start_repl(repl);
}
