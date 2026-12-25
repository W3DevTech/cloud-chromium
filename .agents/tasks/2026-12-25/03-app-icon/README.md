# New app icon: "Sunrise bar" (option J)

Chosen by the owner on 2026-12-25. Not applied yet: queued after the local agent work.

- `icon-main.svg`: 48 px and up. `icon-small.svg`: 32 px and below. `icon-1024.png`: the main art, transparent.
- To change: `scripts/chromium/cloudchromium-icon.png` (512 px), the Mac `app.icns` with all sizes (patch 0010), and the Linux logos, which still look like Chromium's. Check first which files the launcher, window, About page and new tab use: `chrome/app/theme/chromium/product_logo*`, `chrome/app/theme/chromium/linux/`, `chrome/app/theme/default_*_percent/chromium/`, `components/resources/default_*_percent/chromium/`. Look at Windows too.
- Done when the icon shows in the Linux launcher, window and in-app places, and `app.icns` is regenerated. No Mac build only for this.
- Not part of it: the website and the video. The next video render picks up the new 512 px file by itself.
- A quick web search found no obvious lookalike. That is not a trademark check.
