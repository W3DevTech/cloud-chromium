"""Require each sidebar acceptance case to execute successfully in the native launcher."""
import json
import sys
from pathlib import Path

cases = (
    "SpaceWindowsUseVerticalTabNavigationByDefault",
    "RestoresPerSpaceSidebarPresentation",
    "SidebarCreatesAndReopensPersistentLocalSpace",
)
runs = json.loads(Path(sys.argv[1]).read_text())["per_iteration_data"]
if not runs:
    sys.exit("No native sidebar test iterations")
for case in cases:
    name = "SpaceSidebarBrowserTest." + case
    for run in runs:
        outcomes = run.get(name)
        if not outcomes or outcomes[-1].get("status") != "SUCCESS":
            sys.exit("Missing or unsuccessful native sidebar test: " + name)
