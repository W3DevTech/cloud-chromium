#!/usr/bin/env python3
"""Dump the native (non-web-content) accessibility tree of one browser process as JSON.

Usage: atspi-dump.py PID

The browser must run with ACCESSIBILITY_ENABLED=1 on the same session bus as this
script (the tour runs both under dbus-run-session). Web page contents are not
descended into: the tour verifies pages through DevTools, and this helper only
describes Chromium's native UI (sidebar, tab strip, omnibox, dialogs).

Output is always one JSON document on stdout. Errors are reported as
{"ok": false, "error": "..."} with exit status 0 so callers can log and retry.
"""
import json
import sys

MAX_NODES = 4000
MAX_DEPTH = 40


def main():
    try:
        pid = int(sys.argv[1])
    except (IndexError, ValueError):
        print(json.dumps({"ok": False, "error": "usage: atspi-dump.py PID"}))
        return
    try:
        import gi
        gi.require_version("Atspi", "2.0")
        from gi.repository import Atspi
    except Exception as error:  # noqa: BLE001 - report any import failure as data
        print(json.dumps({"ok": False, "error": "atspi-unavailable: %s" % type(error).__name__}))
        return

    Atspi.init()
    try:
        windows = []
        desktop = Atspi.get_desktop(0)
        budget = [MAX_NODES]
        for app_index in range(desktop.get_child_count()):
            app = desktop.get_child_at_index(app_index)
            if app is None:
                continue
            try:
                if app.get_process_id() != pid:
                    continue
            except Exception:  # noqa: BLE001
                continue
            for window_index in range(app.get_child_count()):
                window = app.get_child_at_index(window_index)
                if window is None:
                    continue
                windows.append(describe_window(Atspi, window, budget))
        print(json.dumps({"ok": True, "pid": pid, "windows": windows, "truncated": budget[0] <= 0}))
    except Exception as error:  # noqa: BLE001
        print(json.dumps({"ok": False, "error": "atspi-failure: %s" % type(error).__name__}))
    finally:
        Atspi.exit()


def extents(Atspi, node):
    try:
        iface = node.get_component_iface()
        if iface is None:
            return None
        box = iface.get_extents(Atspi.CoordType.SCREEN)
        return {"x": box.x, "y": box.y, "w": box.width, "h": box.height}
    except Exception:  # noqa: BLE001
        return None


def describe(Atspi, node, depth):
    states = node.get_state_set()
    box = extents(Atspi, node) or {}
    return {
        "role": node.get_role_name(),
        "name": node.get_name() or "",
        "depth": depth,
        "showing": states.contains(Atspi.StateType.SHOWING),
        "focused": states.contains(Atspi.StateType.FOCUSED),
        "selected": states.contains(Atspi.StateType.SELECTED),
        "active": states.contains(Atspi.StateType.ACTIVE),
        "checked": states.contains(Atspi.StateType.CHECKED) or states.contains(Atspi.StateType.PRESSED),
        **box,
    }


def describe_window(Atspi, window, budget):
    info = describe(Atspi, window, 0)
    nodes = []
    stack = [(window.get_child_at_index(i), 1) for i in range(window.get_child_count() - 1, -1, -1)]
    while stack and budget[0] > 0:
        node, depth = stack.pop()
        if node is None or depth > MAX_DEPTH:
            continue
        budget[0] -= 1
        try:
            entry = describe(Atspi, node, depth)
        except Exception:  # noqa: BLE001
            continue
        nodes.append(entry)
        if entry["role"] == "document web":
            continue
        try:
            count = node.get_child_count()
            stack.extend((node.get_child_at_index(i), depth + 1) for i in range(count - 1, -1, -1))
        except Exception:  # noqa: BLE001
            continue
    info["nodes"] = nodes
    return info


main()
