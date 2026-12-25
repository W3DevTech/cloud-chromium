# Launch video

Source of `public/video/launch.webm` and `launch.mp4` (42 s, 1080p60, silent). Every frame is
a pure function of time in `reel.js`, so each render comes out the same.

Preview: open `reel.html#play` in a browser, or `reel.html#t=12.5` to freeze one moment.
Browsers block local fonts and images from parent folders unless started with
`--allow-file-access-from-files`.

Render (needs ffmpeg, Google Chrome or `CHROME_PATH`, and `playwright-core`, which is not a
dependency of the site: `bun add --no-save playwright-core`), from this folder:

```sh
node render.mjs stills 1            # storyboard in sheet.png
node render.mjs video master.mkv    # about 4 minutes with 4 workers or more
C="-pix_fmt yuv420p -colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv"
ffmpeg -i master.mkv -c:v libsvtav1 -preset 6 -crf 34 $C ../public/video/launch.webm
ffmpeg -i master.mkv -c:v libx264 -preset slow -crf 22 $C -movflags +faststart ../public/video/launch.mp4
```

Keep the on-screen claims in step with `src/data/capabilities.ts`: the "Coming in the next
release" and "Experimental" labels go when those facts change.
