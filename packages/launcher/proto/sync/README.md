# Chromium sync protocol (.proto files)

These files are verbatim copies of `components/sync/protocol/*.proto` from the
Chromium tree this project builds (`deps/chromium`):

- Chromium version: 155.0.8052.0
- Chromium revision: f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1
- Copied: the transitive import closure of `sync.proto` (80 files)
- License: BSD 3-clause. Each file keeps its copyright header and `LICENSE` is
  Chromium's license file.

Imports inside the files read `components/sync/protocol/<name>.proto`; the
launcher resolves them to this directory (see `src/sync-proto.ts`).

`../sync-descriptor.json` is generated from these files and is what the
launcher loads at run time (so a bundled function needs no file access). After
copying new `.proto` files, regenerate it:

    bun packages/launcher/scripts/build-sync-descriptor.ts

`test/sync-protocol.test.ts` fails when the descriptor is out of date.

To update: copy the files again from the new Chromium revision, update the
revision above, regenerate the descriptor and run the launcher tests.
