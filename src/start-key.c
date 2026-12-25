/* Turn a tap of either Super key into a Start request. Chords belong to the WM. */
#include <fcntl.h>
#include <linux/input.h>
#include <stdbool.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(void) {
    int keyboard = open("/run/sever/keyboard", O_RDONLY);
    if (keyboard < 0) return 1;
    unsigned held = 0;
    bool alone = false;
    struct input_event event;
    while (read(keyboard, &event, sizeof(event)) == sizeof(event)) {
        if (event.type == EV_SYN && event.code == SYN_DROPPED) {
            held = 0;
            alone = false;
            continue;
        }
        if (event.type != EV_KEY) continue;
        if (event.code != KEY_LEFTMETA && event.code != KEY_RIGHTMETA) {
            if (event.value) alone = false;
            continue;
        }
        unsigned bit = event.code == KEY_LEFTMETA ? 1u : 2u;
        if (event.value == 1) {
            unsigned char keys[KEY_MAX / 8 + 1] = {0};
            alone = held == 0 && ioctl(keyboard, EVIOCGKEY(sizeof(keys)), keys) >= 0;
            keys[event.code / 8] &= ~(1u << (event.code % 8));
            for (unsigned i = 0; i < sizeof(keys); i++) if (keys[i]) alone = false;
            held |= bit;
        } else if (event.value == 0 && (held & bit)) {
            held &= ~bit;
            if (!held && alone) {
                int fifo = open("/run/sever/control", O_WRONLY | O_NONBLOCK);
                if (fifo >= 0) { (void)write(fifo, "menu\n", 5); close(fifo); }
            }
            alone = false;
        }
    }
    return 0;
}
