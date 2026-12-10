# QA-01 App icon still stock Chromium in the release

## Report

The icon was updated in `scripts/chromium/cloudchromium-branding.patch`, but the latest release still shows the Chromium icon.

## Cause (verified by reading, not by a macOS launch)

1. Commit `47cb349` adds `cloudchromium-branding.patch` and exists only on local `main`. It is not an ancestor of `origin/main`; tag `v2026-12-09` (`71fb60d`) does not contain the file.
2. No workflow applies `cloudchromium-branding.patch`. `macos-fork-build.yml` applies only `macos-source.patch`, which has no `app.icns` or `CFBundleIcon*` changes.
3. The F2 evidence (`evidence/F2-macos-branding-source-2026-12-06.md`) states building and launching on macOS is "pending". The patch was only shown to apply on Linux.

## Possible second cause to test

The patch deletes `CFBundleIconName` from `chrome/app/app-Info.plist` and `helper-alerts-Info.plist` so macOS falls back to `app.icns`. Chromium 155 also ships an `AppIcon` asset catalog (`Assets.car`). On macOS 26 the catalog may still win. Check which icon the built bundle presents and, if needed, replace or remove the catalog entry instead of only the plist key.

## Work

- Fold the icon (`chrome/app/theme/chromium/mac/app.icns`, binary), the two plist edits and `MAC_BUNDLE_ID=dev.cloudchromium.CloudChromium` into the single patch CI applies (`macos-source.patch`), via `scripts/chromium/macos-source-patch.sh`. Binary hunks need `--binary --full-index`; confirm `git apply` handles them in CI.
- Either delete `cloudchromium-branding.patch` or make it the generated source of truth; do not keep two diverging copies. Update the instruction in `decisions.md` that tells people to apply the separate patch.
- Check the notification helper and other helper apps for their own icons.

## Acceptance

- CI-built `CloudChromium.app` shows the cloud icon in Finder, Dock, app switcher and About; evidence includes a screenshot from a macOS run and `plutil -p` of the bundle plist.
- `CFBundleIdentifier` is `dev.cloudchromium.CloudChromium` in the shipped bundle.
- Evidence file under `evidence/` with the protocol fields from `AGENTS.md`. Release notes mention the bundle ID changed (existing profiles will not carry over from `org.chromium.Chromium`).

## Verification gap

Needs a macOS arm64 build; Linux cannot show the Dock icon.
