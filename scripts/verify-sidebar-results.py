"""Require each sidebar acceptance case to execute successfully in the native launcher."""
import json
import argparse
import sys
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("summary", type=Path)
parser.add_argument(
    "--platform",
    choices=("linux", "mac"),
    default="mac" if sys.platform == "darwin" else "linux",
    help="Native runner platform; defaults to the current host.",
)
args = parser.parse_args()

cases = [
    "SpaceWindowsUseVerticalTabNavigationByDefault",
    "RestoresPerSpaceSidebarPresentation",
    "SidebarCreatesAndReopensPersistentLocalSpace",
]
if args.platform == "mac":
    cases.append("MacAgentInputGateIsScopedToPageAndSpaceWindows")

runs = json.loads(args.summary.read_text())["per_iteration_data"]
if not runs:
    sys.exit("No native sidebar test iterations")
for case in cases:
    name = "SpaceSidebarBrowserTest." + case
    for run in runs:
        outcomes = run.get(name)
        if not outcomes or outcomes[-1].get("status") != "SUCCESS":
            sys.exit("Missing or unsuccessful native sidebar test: " + name)
