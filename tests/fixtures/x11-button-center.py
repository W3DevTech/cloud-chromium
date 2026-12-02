"""Locate a showing push button or tab in the browser's active X11 window."""
import sys

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi


def centers(pid, names, expected_role):
    desktop = Atspi.get_desktop(0)
    stack = [(desktop.get_child_at_index(i), False)
             for i in range(desktop.get_child_count())]
    windows = (Atspi.Role.FRAME, Atspi.Role.WINDOW, Atspi.Role.DIALOG)
    while stack:
        node, active = stack.pop()
        if node is None or node.get_process_id() != pid:
            continue
        role = node.get_role()
        if expected_role == Atspi.Role.PAGE_TAB and role == Atspi.Role.DOCUMENT_WEB:
            continue
        states = node.get_state_set()
        if role in windows:
            active = states.contains(Atspi.StateType.ACTIVE)
        if (active and role == expected_role
                and states.contains(Atspi.StateType.SHOWING) and node.get_name() in names):
            box = node.get_component_iface().get_extents(Atspi.CoordType.SCREEN)
            if box.width > 0 and box.height > 0:
                yield box.x + box.width // 2, box.y + box.height // 2
        stack.extend((node.get_child_at_index(i), active) for i in range(node.get_child_count()))


Atspi.init()
try:
    tab = sys.argv[2] == "--tab"
    names = sys.argv[3:] if tab else sys.argv[2:]
    role = Atspi.Role.PAGE_TAB if tab else Atspi.Role.PUSH_BUTTON
    matches = list(centers(int(sys.argv[1]), set(names), role))
    if len(matches) > 1:
        sys.exit("Multiple matching controls in the active browser window")
    if matches:
        print(*matches[0])
finally:
    Atspi.exit()
