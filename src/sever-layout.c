#include <X11/XKBlib.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    int op, event_base, error, major = XkbMajorVersion, minor = XkbMinorVersion;
    Display *display = XOpenDisplay(NULL);
    if (!display || !XkbQueryExtension(display, &op, &event_base, &error, &major, &minor))
        return 1;
    if (!strcmp(argv[1], "us") || !strcmp(argv[1], "ru") || !strcmp(argv[1], "toggle")) {
        unsigned group = !strcmp(argv[1], "ru");
        if (!strcmp(argv[1], "toggle")) {
            XkbStateRec current;
            if (XkbGetState(display, XkbUseCoreKbd, &current) != Success) return 1;
            group = current.group == 0;
        }
        Bool ok = XkbLockGroup(display, XkbUseCoreKbd, group);
        XCloseDisplay(display);
        return ok ? 0 : 1;
    }
    if (strcmp(argv[1], "watch")) return 2;
    if (!XkbSelectEventDetails(display, XkbUseCoreKbd, XkbStateNotify,
                               XkbGroupStateMask, XkbGroupStateMask)) return 1;
    XkbStateRec state;
    if (XkbGetState(display, XkbUseCoreKbd, &state) != Success) return 1;
    unsigned group = state.group;
    while (1) {
        puts(group == 1 ? "ru" : "us");
        if (fflush(stdout) == EOF) return 1;
        XkbEvent event;
        do {
            XNextEvent(display, &event.core);
        } while (event.type != event_base || event.any.xkb_type != XkbStateNotify ||
                 event.state.group == (int)group);
        group = event.state.group;
    }
}
