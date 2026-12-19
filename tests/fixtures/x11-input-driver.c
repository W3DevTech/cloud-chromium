#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int SendKey(Display* display, KeySym keysym, int down) {
  const KeyCode code = XKeysymToKeycode(display, keysym);
  if (!code || !XTestFakeKeyEvent(display, code, down, CurrentTime)) {
    return 0;
  }
  XFlush(display);
  usleep(12000);
  return 1;
}

static int TypeText(Display* display, const char* text) {
  for (const unsigned char* cursor = (const unsigned char*)text; *cursor; ++cursor) {
    KeySym keysym = NoSymbol;
    int shifted = 0;
    if (islower(*cursor) || isdigit(*cursor)) {
      char name[2] = {(char)*cursor, '\0'};
      keysym = XStringToKeysym(name);
    } else if (isupper(*cursor)) {
      char name[2] = {(char)tolower(*cursor), '\0'};
      keysym = XStringToKeysym(name);
      shifted = 1;
    } else if (*cursor == '-') {
      keysym = XK_minus;
    } else if (*cursor == ' ') {
      keysym = XK_space;
    } else if (*cursor == '.') {
      keysym = XK_period;
    } else if (*cursor == '/') {
      keysym = XK_slash;
    } else if (*cursor == ':') {
      keysym = XK_semicolon;
      shifted = 1;
    } else if (*cursor == '?') {
      keysym = XK_slash;
      shifted = 1;
    } else if (*cursor == '=') {
      keysym = XK_equal;
    } else if (*cursor == '&') {
      keysym = XK_7;
      shifted = 1;
    } else if (*cursor == '_') {
      keysym = XK_minus;
      shifted = 1;
    }
    if (keysym == NoSymbol || (shifted && !SendKey(display, XK_Shift_L, 1)) ||
        !SendKey(display, keysym, 1) || !SendKey(display, keysym, 0) ||
        (shifted && !SendKey(display, XK_Shift_L, 0))) {
      return 0;
    }
  }
  return 1;
}

static KeySym ParseKey(const char* name) {
  if (strcmp(name, "escape") == 0) return XK_Escape;
  if (strcmp(name, "enter") == 0) return XK_Return;
  if (strcmp(name, "tab") == 0) return XK_Tab;
  if (strcmp(name, "t") == 0) return XK_t;
  if (strcmp(name, "l") == 0) return XK_l;
  if (strcmp(name, "w") == 0) return XK_w;
  return NoSymbol;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: x11-input-driver focus | click <x> <y> [text] | drag <x> <y> <x> <y> | hotkey ctrl+t | hotkey ctrl+w | type <text> | press <key>\n");
    return 2;
  }
  Display* display = XOpenDisplay(NULL);
  if (!display) {
    fprintf(stderr, "cannot open isolated X display\n");
    return 3;
  }
  if (strcmp(argv[1], "focus") == 0) {
    Window focused = None;
    int revert = RevertToNone;
    XGetInputFocus(display, &focused, &revert);
    printf("%lu\n", focused);
    XCloseDisplay(display);
    return focused == None ? 4 : 0;
  }
  if (strcmp(argv[1], "type") == 0 && argc == 3) {
    const int ok = TypeText(display, argv[2]);
    XSync(display, False);
    XCloseDisplay(display);
    return ok ? 0 : 5;
  }
  if (strcmp(argv[1], "press") == 0 && argc == 3) {
    const KeySym key = ParseKey(argv[2]);
    const int ok = key != NoSymbol && SendKey(display, key, 1) && SendKey(display, key, 0);
    XSync(display, False);
    XCloseDisplay(display);
    return ok ? 0 : 5;
  }
  if (strcmp(argv[1], "hotkey") == 0 && argc == 3 && strcmp(argv[2], "ctrl+shift+.") == 0) {
    // The agent control view's Take over / Hand back shortcut.
    const int ok = SendKey(display, XK_Control_L, 1) && SendKey(display, XK_Shift_L, 1) &&
        SendKey(display, XK_period, 1) && SendKey(display, XK_period, 0) &&
        SendKey(display, XK_Shift_L, 0) && SendKey(display, XK_Control_L, 0);
    XSync(display, False);
    XCloseDisplay(display);
    return ok ? 0 : 5;
  }
  if (strcmp(argv[1], "hotkey") == 0 && argc == 3 &&
      (strcmp(argv[2], "ctrl+t") == 0 || strcmp(argv[2], "ctrl+l") == 0 || strcmp(argv[2], "ctrl+w") == 0)) {
    const KeySym key = strcmp(argv[2], "ctrl+t") == 0 ? XK_t :
        (strcmp(argv[2], "ctrl+w") == 0 ? XK_w : XK_l);
    const int ok = SendKey(display, XK_Control_L, 1) && SendKey(display, key, 1) &&
        SendKey(display, key, 0) && SendKey(display, XK_Control_L, 0);
    XSync(display, False);
    XCloseDisplay(display);
    return ok ? 0 : 5;
  }
  if (strcmp(argv[1], "drag") == 0 && argc == 6) {
    const int start_x = atoi(argv[2]);
    const int start_y = atoi(argv[3]);
    const int end_x = atoi(argv[4]);
    const int end_y = atoi(argv[5]);
    XTestFakeMotionEvent(display, DefaultScreen(display), start_x, start_y, CurrentTime);
    XFlush(display);
    usleep(100000);
    if (!XTestFakeButtonEvent(display, 1, True, CurrentTime)) {
      XCloseDisplay(display);
      return 4;
    }
    for (int step = 1; step <= 30; ++step) {
      const int x = start_x + ((end_x - start_x) * step) / 30;
      const int y = start_y + ((end_y - start_y) * step) / 30;
      XTestFakeMotionEvent(display, DefaultScreen(display), x, y, CurrentTime);
      XFlush(display);
      usleep(12000);
    }
    if (!XTestFakeButtonEvent(display, 1, False, CurrentTime)) {
      XCloseDisplay(display);
      return 4;
    }
    XSync(display, False);
    XCloseDisplay(display);
    return 0;
  }
  if (strcmp(argv[1], "click") != 0 || argc < 4) {
    XCloseDisplay(display);
    fprintf(stderr, "invalid XTest operation\n");
    return 2;
  }
  const int x = atoi(argv[2]);
  const int y = atoi(argv[3]);
  XTestFakeMotionEvent(display, DefaultScreen(display), x, y, CurrentTime);
  XFlush(display);
  usleep(50000);
  if (!XTestFakeButtonEvent(display, 1, True, CurrentTime) ||
      !XTestFakeButtonEvent(display, 1, False, CurrentTime)) {
    XCloseDisplay(display);
    return 4;
  }
  XFlush(display);
  usleep(50000);
  if (argc > 4 && !TypeText(display, argv[4])) {
    XCloseDisplay(display);
    fprintf(stderr, "unsupported or undeliverable XTest text\n");
    return 5;
  }
  XSync(display, False);
  XCloseDisplay(display);
  return 0;
}
