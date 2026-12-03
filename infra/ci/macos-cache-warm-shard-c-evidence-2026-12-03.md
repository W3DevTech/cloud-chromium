# macOS cache warmer shard C evidence

Date: 2026-12-03
Requested `source_outer_sha` for the shard-C dispatch: `25f712da719f712a6071ab8825cb9d4185435f2c`
Cache-reader workflow run: [47052397770](https://github.com/W3DevTech/cloud-chromium/actions/runs/47052397770)

The shard C manifest contains 600 `content/browser` and `third_party/blink/renderer` object outputs selected from the pinned fork's generated `chrome` Ninja graph. It has zero target overlap with the existing 600-target A and B manifests. The validation artifact records graph membership, source mappings, and 25,995,020 screened source bytes.

The separate cache-reader run (on `verify/mac-cache-reader-1f4d588`, commit `5cea7923cd3de33e9f29fbbeba44302673620cbd`) reported four aggregate C/C++ cache hits, zero misses, and zero cache errors, with the cache configured `ReadOnly`. The run later failed while the broad full-tree build was working on `services/data_decoder` generated targets. The aggregate sccache statistics do not identify which four targets hit, so this evidence supports the shard C area and cache configuration but does not claim per-target coverage or a successful full-tree build.

The published change is limited to the cache-warmer workflow, its cache-warmer script, and this shard manifest, with this evidence note. No application, Chromium source patch, runtime, release package, or production build input is modified. The new shard choice only permits a separate manually dispatched cache-warming job; this change does not dispatch it.
