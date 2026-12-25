#include "install.h"
#include "process.h"
#include "accounts.h"

enum { MAX_ROWS = 16, LINE_BYTES = 96 };
static const struct screen *display;
static unsigned x0, y0, scale, cols, rows, used;
static char history[MAX_ROWS][LINE_BYTES];
static char input[LINE_BYTES];
static unsigned length;
static unsigned excess;
static int discard_line;
static int terminal_active;

static int equals(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static char *put(char *p, const char *s) {
    while (*s) *p++ = *s++;
    return p;
}

static char *put_number(char *p, uint64_t value) {
    char buf[21];
    const char *s = decimal(value, buf);
    while (*s) *p++ = *s++;
    return p;
}

static int split2(char *args, char *first, unsigned first_size, char *second, unsigned second_size) {
    while (*args == ' ') ++args;
    unsigned n = 0;
    while (*args && *args != ' ') {
        if (n + 1 >= first_size) return 0;
        first[n++] = *args++;
    }
    first[n] = 0;
    while (*args == ' ') ++args;
    n = 0;
    while (*args) {
        if (n + 1 >= second_size) return 0;
        second[n++] = *args++;
    }
    second[n] = 0;
    return first[0] != 0;
}

static void paint(unsigned row, const char *s) {
    volatile uint32_t *pixels = (volatile uint32_t *)(uintptr_t)display->address;
    unsigned y = y0 + row * 10 * scale;
    for (unsigned dy = 0; dy < 8 * scale; ++dy)
        for (unsigned dx = 0; dx < cols * 6 * scale; ++dx)
            pixels[(size_t)(y + dy) * display->stride + x0 + dx] = 0x181818;
    draw_text(display, s, x0, y, scale, 0xf0f0f0);
}

static void prompt(void) {
    if (discard_line || excess) {
        paint(used, discard_line ? "Input lost. Press Enter." : "Too long. Backspace or Enter.");
        return;
    }
    char text[LINE_BYTES + 2] = {'>', ' '};
    unsigned first = length > cols - 3 ? length - (cols - 3) : 0;
    unsigned pos = 2;
    for (unsigned i = first; i < length; ++i)
        text[pos++] = input[i];
    text[pos++] = '_';
    text[pos] = 0;
    paint(used, text);
}

static void redraw(void) {
    for (unsigned r = 0; r < rows; ++r)
        paint(r, r < used ? history[r] : "");
    prompt();
}

static void line(const char *s) {
    do {
        if (used == rows - 1) {
            for (unsigned r = 1; r < used; ++r)
                for (unsigned i = 0; i < LINE_BYTES; ++i)
                    history[r-1][i] = history[r][i];
            --used;
        }
        unsigned pos = 0;
        while (*s && pos < cols)
            history[used][pos++] = *s++;
        history[used++][pos] = 0;
    } while (*s);
}

static int require_admin(const char *name) {
    if (security_capable(CAP_ADMIN)) return 1;
    line("Permission denied.");
    serial_text("SEVER NATIVE: DENIED cmd=");
    serial_text(name);
    serial_text("\r\n");
    return 0;
}

static void app_output(const char *message) {
    line(message);
    redraw();
}

void console_message(const char *message) {
    line(message);
    if (terminal_active) redraw();
}

static void size_text(uint64_t bytes, char *out) {
    char number[21];
    char *p = out;
    if (bytes >= 1024 * 1024) {
        const char *whole = decimal(bytes / (1024 * 1024), number);
        while (*whole) *p++ = *whole++;
        uint64_t tenth = (bytes % (1024 * 1024)) / (1024 * 1024 / 10);
        if (tenth) { *p++ = '.'; *p++ = (char)('0' + tenth); }
        *p++ = ' '; *p++ = 'M'; *p++ = 'i'; *p++ = 'B';
    } else {
        const char *kib = decimal((bytes + 1023) / 1024, number);
        while (*kib) *p++ = *kib++;
        *p++ = ' '; *p++ = 'K'; *p++ = 'i'; *p++ = 'B';
    }
    *p = 0;
}

static int command(void) {
    if (!length) return 0;
    char typed[LINE_BYTES + 2] = {'>', ' '};
    for (unsigned i = 0; i <= length; ++i) typed[2+i] = input[i];
    line(typed);
    char *name = input;
    while (*name == ' ') ++name;
    char *args = name;
    while (*args && *args != ' ') ++args;
    if (*args) *args++ = 0;
    while (*args == ' ') ++args;
    if (!*name) return 0;
    if (equals(name, "help")) {
        line("help  echo  ticks  uname  clear  ls  cat  ps  mem  cpu  pci  usb  run");
        line("gpu  acpi  smbios  battery  rtc  poweroff  reboot");
        line("net  dhcp  ping IP  dns NAME  nettest  security  crypto  systest");
        line("install /media/FILE.APP   ls /apps   run /apps/FILE.APP");
        line("whoami  users  useradd NAME PASS  login NAME PASS  logout  passwd OLD NEW");
        line("fuzz  ls -l /home  tcp IP PORT TEXT  https IP PORT HOST PATH  tls");
    } else if (equals(name, "poweroff")) {
        if (!require_admin("poweroff")) return 0;
        line("Powering off...");
        acpi_poweroff();
    } else if (equals(name, "reboot")) {
        if (!require_admin("reboot")) return 0;
        line("Rebooting...");
        acpi_reboot();
    } else if (equals(name, "install")) {
        if (!require_admin("install")) return 0;
        const char *prefix = "/media/";
        unsigned k=0;
        while (prefix[k] && args[k] == prefix[k]) ++k;
        const char *error = !prefix[k] ? install_app(args+k,1) : install_app(args,0);
        line(error ? error : "Installed in /apps.");
        if (error) { serial_text("SEVER INSTALL: "); serial_text(error); serial_text("\r\n"); }
    } else if (equals(name, "whoami")) {
        struct account *a = accounts_current();
        char text[80], *p = text;
        p = put(p, a->name);
        p = put(p, " (uid "); p = put_number(p, a->uid);
        p = put(p, a->admin ? ", admin)" : ", user)");
        *p = 0;
        line(text);
        serial_text("SEVER NATIVE: WHOAMI name="); serial_text(a->name);
        serial_text(" uid="); serial_hex(a->uid);
        serial_text(" admin="); serial_hex(a->admin);
        serial_text("\r\n");
    } else if (equals(name, "users")) {
        for (unsigned i = 0; i < ACCOUNT_MAX; ++i) {
            struct account *a = accounts_at(i);
            if (!a) continue;
            char text[80], *p = text;
            p = put(p, a->name);
            p = put(p, " (uid "); p = put_number(p, a->uid);
            p = put(p, a->admin ? ", admin)" : ", user)");
            *p = 0;
            line(text);
        }
    } else if (equals(name, "useradd")) {
        char user[ACCOUNT_NAME], pass[64];
        if (!require_admin("useradd")) {
        } else if (!split2(args, user, sizeof(user), pass, sizeof(pass)) || !pass[0]) {
            line("Usage: useradd NAME PASSWORD");
        } else {
            int ok = accounts_add(user, pass, 0);
            line(ok ? "User created." : "Cannot create user.");
            serial_text("SEVER NATIVE: USERADD ok="); serial_hex((uint64_t)ok);
            serial_text(" uid="); serial_hex(accounts_uid());
            serial_text("\r\n");
        }
    } else if (equals(name, "login")) {
        char user[ACCOUNT_NAME], pass[64];
        if (!split2(args, user, sizeof(user), pass, sizeof(pass))) {
            line("Usage: login NAME PASSWORD");
        } else {
            int ok = accounts_login(user, pass);
            char text[80], *p = text;
            if (ok) { p = put(p, "Logged in as "); p = put(p, user); p = put(p, "."); }
            else p = put(p, "Login failed.");
            *p = 0;
            line(text);
            serial_text("SEVER NATIVE: LOGIN ok="); serial_hex((uint64_t)ok);
            serial_text(" uid="); serial_hex(accounts_uid());
            serial_text("\r\n");
        }
    } else if (equals(name, "logout")) {
        accounts_logout();
        line("Logged out.");
        serial_text("SEVER NATIVE: LOGOUT uid="); serial_hex(accounts_uid()); serial_text("\r\n");
    } else if (equals(name, "passwd")) {
        char old[64], fresh[64];
        if (!split2(args, old, sizeof(old), fresh, sizeof(fresh)) || !fresh[0]) {
            line("Usage: passwd OLD NEW");
        } else {
            int ok = accounts_set_password(equals(old, "-") ? "" : old, fresh);
            line(ok ? "Password changed." : "Wrong password.");
            serial_text("SEVER NATIVE: PASSWD ok="); serial_hex((uint64_t)ok); serial_text("\r\n");
        }
    } else if (equals(name, "run")) {
        char *tail = args;
        while (*tail && *tail != ' ') ++tail;
        if (*tail) *tail++ = 0;
        while (*tail == ' ') ++tail;
        if (is_window_app(args)) {
            int result = spawn_program(args, tail);
            if (result < 0) {
                line(result == -3 ? "Program not found." : result == -4 ? "Cannot read program." :
                     result == -5 ? "Invalid program image." :
                     result == -7 ? "Not enough memory." : "Cannot start program.");
                return 0;
            }
            desktop_return_to_terminal();
            return 1;
        }
        run_program(args, tail, app_output);
        if (dismiss_note_window()) draw_terminal_frame(display);
    } else if (equals(name, "ps")) {
        list_tasks(line);
        list_processes(line);
    } else if (equals(name, "cpu")) {
        cpu_report(line);
    } else if (equals(name, "pci")) {
        pci_report(line);
    } else if (equals(name, "usb")) {
        usb_report(line);
    } else if (equals(name, "gpu")) {
        gpu_report(line);
    } else if (equals(name, "acpi")) {
        acpi_report(line);
    } else if (equals(name, "smbios")) {
        smbios_report(line);
    } else if (equals(name, "battery")) {
        battery_report(line);
    } else if (equals(name, "rtc")) {
        rtc_report(line);
    } else if (equals(name, "net")) {
        net_report(line);
    } else if (equals(name, "dhcp")) {
        net_dhcp(line);
    } else if (equals(name, "ping")) {
        net_ping(args, line);
    } else if (equals(name, "dns")) {
        net_dns(args, line);
    } else if (equals(name, "nettest")) {
        net_selftest(line);
    } else if (equals(name, "crypto")) {
        int ok = ed25519_selftest();
        line(ok ? "Ed25519: OK" : "Ed25519: FAIL");
        serial_text("SEVER NATIVE: CRYPTO ed25519=");
        serial_hex((uint64_t)ok);
        serial_text("\r\n");
    } else if (equals(name, "systest")) {
        process_selftest(line);
        process_kpti_selftest(line);
        accounts_selftest(line);
        iommu_selftest(line);
        tls_selftest(line);
    } else if (equals(name, "tcp")) {
        net_tcp_command(args, line);
    } else if (equals(name, "https")) {
        net_https_command(args, line);
    } else if (equals(name, "tls")) {
        tls_selftest(line);
    } else if (equals(name, "fuzz")) {
        home_fuzz(line);
        usb_fuzz(line);
        desktop_fuzz(line);
        draw_terminal_frame(display);
    } else if (equals(name, "security")) {
        security_report(line);
    } else if (equals(name, "mem")) {
        uint64_t total = pmm_total_pages(), used = pmm_used_pages(), free = pmm_free_pages();
        char total_text[24], used_text[24], free_text[24], text[96];
        size_text(total * 4096, total_text);
        size_text(used * 4096, used_text);
        size_text(free * 4096, free_text);
        char *p = text;
        const char *parts[] = {"Memory: ", total_text, " usable, ", used_text, " used, ", free_text, " free"};
        for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
            const char *s = parts[i];
            while (*s) *p++ = *s++;
        }
        *p = 0;
        line(text);
        serial_text("SEVER NATIVE: MEM total="); serial_hex(total);
        serial_text(" used="); serial_hex(used);
        serial_text(" free="); serial_hex(free);
        serial_text("\r\n");
    } else if (equals(name, "ls")) {
        if (equals(args, "/home") || equals(args, "/home/")) home_read(NULL, line);
        else if (equals(args, "-l /home") || equals(args, "-l /home/")) home_list_long(line, line);
        else if (equals(args,"/media") || equals(args,"/media/")) media_directory(line,line);
        else if (equals(args,"/apps") || equals(args,"/apps/")) installed_list(line,line);
        else if (!*args || equals(args, "/")) cd_list(line);
        else line("Directory not found.");
    } else if (equals(name, "cat")) {
        const char *prefix = "/home/";
        unsigned i = 0;
        while (prefix[i] && prefix[i] == args[i]) ++i;
        if (!prefix[i]) home_read(args+i, line);
        else cd_cat(args, line);
    } else if (equals(name, "echo")) {
        line(args);
    } else if (equals(name, "ticks")) {
        uint64_t n = timer_ticks();
        serial_text("SEVER NATIVE: TICKS ");
        serial_hex(n);
        serial_text("\r\n");
        char number[21];
        line(decimal(n, number));
    } else if (equals(name, "uname")) {
        line("Sever x86_64");
    } else if (equals(name, "clear")) {
        used = 0;
    } else {
        line("Unknown command. Type help.");
    }
    return 0;
}

_Noreturn void run_console(const struct screen *screen) {
    display = screen;
    scale = screen->width >= 640 && screen->height >= 400 ? 2 : 1;
    x0 = scale == 2 ? 32 : 8;
    y0 = screen->height >= 230 ? 182 : 0;
    cols = (screen->width - 2*x0) / (6*scale);
    if (cols >= LINE_BYTES) cols = LINE_BYTES - 1;
    rows = (screen->height - y0) / (10*scale);
    if (rows > MAX_ROWS) rows = MAX_ROWS;
    int mounted = mount_cd();
    serial_text(mounted ? "SEVER NATIVE: CD READY\r\n" : "SEVER NATIVE: CD UNAVAILABLE\r\n");
    line(mounted ? "Boot CD mounted. Type help for commands." : "Boot CD unavailable. Type help.");
    int graphical = screen->width >= 640 && screen->height >= 480;
    int enter_desktop = graphical;
    terminal_active = 1;
    start_tasks();
    redraw();
    if (!graphical) serial_text("SEVER NATIVE: CONSOLE READY\r\n");
    for (;;) {
        if (enter_desktop) {
            terminal_active = 0;
            const char *action = open_desktop(screen);
            terminal_active = 1;
            draw_terminal_frame(screen);
            if (*action) {
                length = 0;
                while (*action && length < sizeof(input)-1) input[length++] = *action++;
                input[length] = 0;
                int to_desktop = command();
                input[0] = 0; length = 0; excess = 0; discard_line = 0;
                if (to_desktop) { enter_desktop = 1; continue; }
            }
            redraw();
            enter_desktop = 0;
            terminal_pointer(1);
            serial_text("SEVER NATIVE: CONSOLE READY\r\n");
        }
        struct input_event event = read_input();
        int c = event.key;
        terminal_pointer(0);
        if ((c == 27 || c == KEY_START || (!c && terminal_mouse(&event))) && graphical) {
            enter_desktop = 1;
            continue;
        }
        if (c == KEY_CLOCK && screen->height >= 512 && screen->width >= 640) {
            char buf[21];
            draw_text(display, "Uptime (s)", 32, screen->height-32, 2, 0xbcbcbc);
            unsigned y = screen->height-32;
            volatile uint32_t *pixels = (void *)(uintptr_t)display->address;
            for (unsigned dy = 0; dy < 14; ++dy)
                for (unsigned x = 164; x < 360; ++x) pixels[(size_t)(y+dy)*screen->stride+x] = 0x181818;
            draw_text(display, decimal(uptime_seconds(), buf), 164, y, 2, 0xbcbcbc);
        }
        if (c < 0) {
            discard_line = 1;
            prompt();
        } else if (c == 13) {
            int to_desktop = 0;
            if (discard_line || excess) {
                line("Incomplete command discarded.");
                serial_text("SEVER NATIVE: INPUT DISCARDED\r\n");
            } else to_desktop = command();
            length = 0;
            discard_line = 0;
            excess = 0;
            input[0] = 0;
            if (to_desktop) { enter_desktop = 1; continue; }
            redraw();
        } else if (c == 8) {
            if (excess) --excess;
            else if (length) input[--length] = 0;
            prompt();
        } else if (c < 32 || c > 126) {
            /* Pointer motion, clock refreshes and desktop shortcuts are not text. */
        } else if (length < sizeof(input) - 1) {
            input[length++] = (char)c;
            input[length] = 0;
            prompt();
        } else {
            if (excess < UINT32_MAX) ++excess;
            prompt();
        }
        terminal_pointer(1);
    }
}
