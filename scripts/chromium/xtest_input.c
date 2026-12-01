#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void settle(void) {
  struct timespec delay = {.tv_sec = 0, .tv_nsec = 150000000};
  nanosleep(&delay, NULL);
}

int main(int argc, char **argv) {
  Display *display = XOpenDisplay(NULL);
  if (!display) {
    fprintf(stderr, "XOpenDisplay failed\n");
    return 2;
  }
  int event_base = 0;
  int error_base = 0;
  int major = 0;
  int minor = 0;
  if (!XTestQueryExtension(display, &event_base, &error_base, &major,
                           &minor)) {
    fprintf(stderr, "XTest extension unavailable\n");
    XCloseDisplay(display);
    return 2;
  }

  if (argc == 4 && strcmp(argv[1], "click") == 0) {
    int x = atoi(argv[2]);
    int y = atoi(argv[3]);
    XTestFakeMotionEvent(display, DefaultScreen(display), x, y, CurrentTime);
    XTestFakeButtonEvent(display, 1, True, CurrentTime);
    XTestFakeButtonEvent(display, 1, False, CurrentTime);
  } else if (argc == 3 && strcmp(argv[1], "key") == 0 &&
             strlen(argv[2]) == 1) {
    KeySym symbol = XStringToKeysym(argv[2]);
    KeyCode keycode = XKeysymToKeycode(display, symbol);
    if (!symbol || !keycode) {
      fprintf(stderr, "Unknown key symbol: %s\n", argv[2]);
      XCloseDisplay(display);
      return 2;
    }
    XTestFakeKeyEvent(display, keycode, True, CurrentTime);
    XTestFakeKeyEvent(display, keycode, False, CurrentTime);
  } else {
    fprintf(stderr, "Usage: xtest_input click X Y | key KEYSYM\n");
    XCloseDisplay(display);
    return 2;
  }

  XSync(display, False);
  settle();
  XCloseDisplay(display);
  return 0;
}
