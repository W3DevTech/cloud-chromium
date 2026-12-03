"""Require each selected native acceptance case to execute successfully."""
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

sidebar_cases = [
    "SpaceWindowsUseVerticalTabNavigationByDefault",
    "RestoresPerSpaceSidebarPresentation",
    "SidebarCreatesAndReopensPersistentLocalSpace",
    "CrossSpaceDropRequestsUrlReopenWithoutAdoptingTab",
]
if args.platform == "mac":
    sidebar_cases.append("MacAgentInputGateIsScopedToPageAndSpaceWindows")
cases = ["SpaceSidebarBrowserTest." + case for case in sidebar_cases]
if args.platform == "mac":
    cases.extend([
        "SpaceProfileManagerBrowserTest.AllocatesStableIsolatedSpaceProfilesAndWindows",
        "SpaceProfileManagerBrowserTest.AdoptsProfileWindowsWithoutChangingCanonicalSelection",
        "SpaceProfileManagerBrowserTest.RejectsInvalidSpaceIdsBeforeProfileCreation",
        "SpaceProfileManagerBrowserTest.ActualProfileDestructionRebindsSpaceAndAppliesNewLeaseEpoch",
        "SpaceProfileManagerBrowserTest.PreservesIndependentOriginStorageAcrossBrowserRestart",
        "SpaceProfileManagerBrowserTest.PreservesIndependentOriginStorageAcrossProfileUnloadAndReopen",
        "DevToolsActionExecutorBrowserTest.NavigatesCapturesScreenshotAndEvaluates",
        "DevToolsActionExecutorBrowserTest.PerformsNativeAxClickAndFill",
        "SnapshotRefsBrowserTest.InvalidatesRefsAcrossDocumentAndSameDocumentNavigation",
    ])

summary = json.loads(args.summary.read_text())
# Chromium records the selected PRE_ cases in test_locations. Its launcher folds
# each setup failure into the corresponding main case in per_iteration_data.
restart_setups = ["SpaceSidebarBrowserTest.PRE_RestoresPerSpaceSidebarPresentation"]
if args.platform == "mac":
    restart_setups.append(
        "SpaceProfileManagerBrowserTest.PRE_PreservesIndependentOriginStorageAcrossBrowserRestart"
    )
for name in restart_setups:
    if name not in summary.get("test_locations", {}):
        sys.exit("Missing native restart setup: " + name)

runs = summary["per_iteration_data"]
if not runs:
    sys.exit("No native acceptance test iterations")
for name in cases:
    for run in runs:
        outcomes = run.get(name)
        if not outcomes or any(
            outcome.get("status") != "SUCCESS"
            or any(part.get("type") == "skip" for part in outcome.get("result_parts", []))
            for outcome in outcomes
        ):
            sys.exit("Missing or unsuccessful native acceptance test: " + name)
