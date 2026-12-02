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

static int has_ancestor(Display *display, Window child, Window ancestor) {
  Window current = child;
  while (current != None) {
    if (current == ancestor) return 1;
    Window root = None, parent = None, *children = NULL;
    unsigned int child_count = 0;
    if (!XQueryTree(display, current, &root, &parent, &children, &child_count)) {
      if (children) XFree(children);
      return 0;
    }
    if (children) XFree(children);
    if (parent == current) return 0;
    current = parent;
  }
  return 0;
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

  if (argc == 5 && strcmp(argv[1], "click") == 0) {
    int x = atoi(argv[2]);
    int y = atoi(argv[3]);
    Window expected = (Window)strtoul(argv[4], NULL, 10);
    XWindowAttributes attributes;
    if (!expected || !XGetWindowAttributes(display, expected, &attributes) ||
        attributes.map_state != IsViewable) {
      fprintf(stderr, "Expected browser window is not mapped: %lu\n",
              (unsigned long)expected);
      XCloseDisplay(display);
      return 3;
    }
    if (!XTestFakeMotionEvent(display, DefaultScreen(display), x, y,
                              CurrentTime)) {
      fprintf(stderr, "XTestFakeMotionEvent failed\n");
      XCloseDisplay(display);
      return 3;
    }
    XSync(display, False);
    Window root_return = None, child_return = None;
    int root_x = 0, root_y = 0, window_x = 0, window_y = 0;
    unsigned int mask = 0;
    int translated_x = 0, translated_y = 0;
    Window translated_child = None;
    if (!XTranslateCoordinates(display, expected, DefaultRootWindow(display),
                               0, 0, &translated_x, &translated_y,
                               &translated_child) ||
        !XQueryPointer(display, DefaultRootWindow(display), &root_return,
                       &child_return, &root_x, &root_y, &window_x, &window_y,
                       &mask) ||
        child_return == None || !has_ancestor(display, expected, child_return) ||
        root_x != x || root_y != y || root_x < translated_x ||
        root_y < translated_y || root_x >= translated_x + attributes.width ||
        root_y >= translated_y + attributes.height) {
      fprintf(stderr,
              "Pointer (%d,%d) is not over expected window %lu at (%d,%d) "
              "size %dx%d (root child %lu)\n",
              root_x, root_y, (unsigned long)expected, translated_x,
              translated_y, attributes.width, attributes.height,
              (unsigned long)child_return);
      XCloseDisplay(display);
      return 4;
    }
    if (!XTestFakeButtonEvent(display, 1, True, CurrentTime) ||
        !XTestFakeButtonEvent(display, 1, False, CurrentTime)) {
      fprintf(stderr, "XTestFakeButtonEvent failed\n");
      XCloseDisplay(display);
      return 3;
    }
  } else if (argc == 4 && strcmp(argv[1], "key") == 0 &&
             strlen(argv[2]) == 1) {
    Window expected = (Window)strtoul(argv[3], NULL, 10);
    Window focus = None;
    int revert = 0;
    XGetInputFocus(display, &focus, &revert);
    if (!expected || focus == None ||
        !has_ancestor(display, focus, expected)) {
      fprintf(stderr, "Keyboard focus %lu is outside expected window %lu\n",
              (unsigned long)focus, (unsigned long)expected);
      XCloseDisplay(display);
      return 4;
    }
    KeySym symbol = XStringToKeysym(argv[2]);
    KeyCode keycode = XKeysymToKeycode(display, symbol);
    if (!symbol || !keycode) {
      fprintf(stderr, "Unknown key symbol: %s\n", argv[2]);
      XCloseDisplay(display);
      return 2;
    }
    if (!XTestFakeKeyEvent(display, keycode, True, CurrentTime) ||
        !XTestFakeKeyEvent(display, keycode, False, CurrentTime)) {
      fprintf(stderr, "XTestFakeKeyEvent failed\n");
      XCloseDisplay(display);
      return 3;
    }
  } else {
    fprintf(stderr,
            "Usage: xtest_input click X Y WINDOW | key KEYSYM WINDOW\n");
    XCloseDisplay(display);
    return 2;
  }

  XSync(display, False);
  settle();
  XCloseDisplay(display);
  return 0;
}
