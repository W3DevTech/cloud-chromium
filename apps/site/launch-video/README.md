# Launch video

Source of `public/video/launch.webm` and `launch.mp4` (42 s, 1080p60, with music and effects). Every frame is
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
node soundtrack.mjs raw.wav
ffmpeg -i raw.wav -af loudnorm=I=-16:TP=-1.5:LRA=11 -ar 48000 mix.wav
ffmpeg -i master.mkv -i mix.wav -c:v libsvtav1 -preset 6 -crf 34 $C -c:a libopus -b:a 112k ../public/video/launch.webm
ffmpeg -i master.mkv -i mix.wav -c:v libx264 -preset slow -crf 22 $C -c:a aac -b:a 160k -movflags +faststart ../public/video/launch.mp4
```

The soundtrack is original and synthesised by `soundtrack.mjs`, with no samples, so there is
nothing to license. Its effects are placed by hand at the times used in `reel.js`: move both
together.

Keep the on-screen claims in step with `src/data/capabilities.ts`: the "Coming in the next
release" and "Experimental" labels go when those facts change.
