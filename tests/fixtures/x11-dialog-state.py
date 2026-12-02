"""Read one matching native Chromium confirmation and its visible buttons over AT-SPI."""
import json
import sys

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi


def labels(node):
    values = [node.get_name() or "", node.get_description() or ""]
    if node.get_role() not in {
        Atspi.Role.TEXT, Atspi.Role.LABEL, Atspi.Role.STATIC, Atspi.Role.PARAGRAPH,
    }:
        return values
    try:
        text = node.get_text_iface()
        value = Atspi.Text.get_text(text, 0, Atspi.Text.get_character_count(text)) \
            if text is not None else ""
        if value:
            values.append(value)
    except (AttributeError, TypeError):
        pass
    return values


def inspect_subtree(root, pid, expected_prompt):
    visited = 0
    prompt_visible = False
    buttons = {"Cancel": [], "Yes": []}
    role = root.get_role()
    if role == Atspi.Role.DOCUMENT_WEB or root.get_process_id() != pid:
        return None
    states = root.get_state_set()
    showing = states.contains(Atspi.StateType.SHOWING)
    if showing:
        node_labels = labels(root)
        prompt_visible = any(expected_prompt in value for value in node_labels)
        if role == Atspi.Role.PUSH_BUTTON:
            for name in buttons:
                if any(value == name for value in node_labels):
                    box = root.get_component_iface().get_extents(Atspi.CoordType.SCREEN)
                    if box.width > 0 and box.height > 0:
                        buttons[name].append({
                            "x": box.x + box.width // 2,
                            "y": box.y + box.height // 2,
                        })
    visited += 1
    candidates = []
    for index in range(root.get_child_count()):
        child = inspect_subtree(root.get_child_at_index(index), pid, expected_prompt)
        if child is None:
            continue
        visited += child["visited"]
        prompt_visible = prompt_visible or child["promptVisible"]
        for name in buttons:
            buttons[name].extend(child["buttons"][name])
        if child["candidate"] is not None:
            candidates.append(child["candidate"])
        if visited > 10000:
            sys.exit("AT-SPI window exceeded the bounded dialog inspection limit")
    candidate = None
    if candidates:
        signatures = {json.dumps(value["buttons"], sort_keys=True) for value in candidates}
        if len(signatures) > 1:
            sys.exit("Distinct Cancel/Yes button centers matched the source-title confirmation")
        candidate = min(candidates, key=lambda value: value["visited"])
    elif prompt_visible and all(len(buttons[name]) == 1 for name in buttons):
        candidate = {"buttons": buttons, "visited": visited, "containerRole": str(role)}
    return {
        "visited": visited,
        "promptVisible": prompt_visible,
        "buttons": buttons,
        "candidate": candidate,
    }


def same_buttons(left, right):
    return left["buttons"] == right["buttons"]


def contains(outer, inner):
    return (outer["x"] <= inner["x"] and outer["y"] <= inner["y"] and
            outer["x"] + outer["width"] >= inner["x"] + inner["width"] and
            outer["y"] + outer["height"] >= inner["y"] + inner["height"])


Atspi.init()
try:
    pid = int(sys.argv[1])
    source_title = sys.argv[2]
    expected_prompt = (
        f"Reopen the URL from {source_title} in the selected Space? "
        "The source tab will stay here."
    )
    desktop = Atspi.get_desktop(0)
    stack = [(desktop.get_child_at_index(i), False)
             for i in range(desktop.get_child_count())]
    matching = []
    ambiguous = False
    visited = 0
    window_roles = {Atspi.Role.FRAME, Atspi.Role.WINDOW, Atspi.Role.DIALOG}
    while stack:
        node, active = stack.pop()
        if node is None or node.get_process_id() != pid:
            continue
        visited += 1
        if visited > 30000:
            sys.exit("AT-SPI tree exceeded the bounded dialog inspection limit")
        role = node.get_role()
        if role == Atspi.Role.DOCUMENT_WEB:
            continue
        states = node.get_state_set()
        if role in window_roles:
            active = states.contains(Atspi.StateType.ACTIVE)
            if active and states.contains(Atspi.StateType.SHOWING):
                summary = inspect_subtree(node, pid, expected_prompt)
                if summary and summary["promptVisible"]:
                    if summary["candidate"] is None:
                        ambiguous = True
                    else:
                        box = node.get_component_iface().get_extents(Atspi.CoordType.SCREEN)
                        summary["candidate"]["windowRole"] = str(role)
                        summary["candidate"]["windowBounds"] = {
                            "x": box.x, "y": box.y, "width": box.width, "height": box.height,
                        }
                        matching.append(summary["candidate"])
                continue
        stack.extend((node.get_child_at_index(i), active)
                     for i in range(node.get_child_count()))
    if len(matching) > 1:
        view_signatures = {
            json.dumps({key: item[key] for key in (
                "windowRole", "windowBounds", "containerRole", "buttons",
            )}, sort_keys=True)
            for item in matching
        }
        if len(view_signatures) == 1:
            matching = [matching[0]]
        else:
            dialogs = [item for item in matching if item["windowRole"] == str(Atspi.Role.DIALOG)]
            frames = [item for item in matching if item["windowRole"] == str(Atspi.Role.FRAME)]
            if (len(matching) == 2 and len(dialogs) == 1 and len(frames) == 1 and
                    same_buttons(dialogs[0], frames[0]) and
                    dialogs[0]["containerRole"] == frames[0]["containerRole"] and
                    contains(frames[0]["windowBounds"], dialogs[0]["windowBounds"])):
                matching = dialogs
            else:
                diagnostic = [{
                    "windowRole": item["windowRole"],
                    "windowBounds": item["windowBounds"],
                    "containerRole": item["containerRole"],
                    "buttons": item["buttons"],
                } for item in matching]
                sys.exit("Multiple distinct active confirmation controls: " + json.dumps(diagnostic))
    if ambiguous:
        sys.exit("The source-title confirmation did not expose one Cancel and one Yes control")
    candidate = matching[0] if matching else None
    buttons = candidate["buttons"] if candidate else {"Cancel": [], "Yes": []}
    cancel_center = buttons["Cancel"][0] if buttons["Cancel"] else None
    yes_center = buttons["Yes"][0] if buttons["Yes"] else None
    print(json.dumps({
        "promptVisible": candidate is not None,
        "cancelVisible": cancel_center is not None,
        "yesVisible": yes_center is not None,
        "cancelCenter": cancel_center,
        "yesCenter": yes_center,
        "visited": candidate["visited"] if candidate else visited,
    }))
finally:
    Atspi.exit()
