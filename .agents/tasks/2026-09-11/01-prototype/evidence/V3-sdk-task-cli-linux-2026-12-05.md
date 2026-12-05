# V3 SDK Task CLI reproduction on Linux

**Result:** the documented `sdk-page-snapshot.ts` Task CLI example completed against a fresh product session and the approved packaged Linux fork. The CLI used a real Chromium worker, a local project Go Dex issuer, a pre-opened page, and an active Task. No bearer token or Dex password was recorded here.

## Source and artifacts

- Fresh shallow clone of public `main`: outer commit `0f2381bfa3c72fdcdeda3a9913f4a7573175039f`; `origin/main` resolved to the same commit at run time; Git status was clean after `bun install` and the run.
- Fork gitlink: `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`.
- Native patch SHA-256: `a68a7aa26253c18d8098f3837542b95a7ffcd7dc7719047481c918e4b0463a25`.
- Bun: `1.4.2`.
- Packaged Chromium version: `155.0.8052.0`.
- Packaged executable SHA-256: `65538d1ec85307a8189252b354f0a9f7feee4141d835fe7315a991259cd5c6f2`.

The fresh source checkout's current patch digest (`a68a7aa…`) and the
executable's producer identity are distinct. The approved executable is the
previously verified Linux package from run `47049699028`, produced at outer
commit `25f712da719f712a6071ab8825cb9d4185435f2c` with patch digest
`bd77b0c323095540631f0ea81fe155e2adf243731ca51302750f7e04804afa78`.
This CLI reproduction exercises the current public-main TypeScript example
against that approved browser; it does not claim the executable was rebuilt
from commit `0f2381b` or patch `a68a7aa…`.

## Reproduction

`bun install` completed in the fresh checkout. Project Go Dex ran on loopback port `29643`; the control plane and authenticated product commands ran on `28687`; the synthetic local page ran on `29999`; the product callback used the documented `49152` port. Dex credentials, product session, service logs, state, and Chromium profiles stayed in a private mode-700 directory. The control plane used the Dex issuer, client `cloud-chromium`, and callback `http://127.0.0.1:49152/callback`; it launched the packaged executable headlessly with an isolated user-data root and state file.

The product session was created by the documented sign-in entry point (with the private Dex CA trusted by Bun):

```sh
NODE_EXTRA_CA_CERTS="$RUN/dex/issuer.crt" \
  bun services/auth-server/sign-in.ts http://127.0.0.1:28687 "$RUN/product-session.json"
```

A separate setup process used the signed-in SDK session to read the current product Space, confirm the already-open `page-1`, navigate it to the synthetic proof page, create `task-1`, and bind that page under label `proof` with keep-on-finish. Both Task creation and binding returned `applied`. The current scope was Space `manual-space`, lease epoch `1`, runtime generation `1`, page `page-1`, document generation `3`.

The documented example was run from the fresh checkout with the operator token unset:

```sh
CLOUD_CHROME_COMMAND_URL=http://127.0.0.1:28687/product/commands \
CLOUD_CHROME_PRODUCT_SESSION_PATH="$RUN/product-session.json" \
CLOUD_CHROME_EXAMPLE_PAGE_ID=page-1 \
CLOUD_CHROME_EXAMPLE_DOCUMENT_GENERATION=3 \
  bun apps/cli/src/entry.ts run --space manual-space --task task-1 \
    --epoch 1 --runtime-generation 1 examples/sdk-page-snapshot.ts
```

The CLI exited `0` and returned `status: completed`. The applied value identified the expected page and document generation, URL `http://127.0.0.1:29999/`, title `SDK Task CLI proof`, and a snapshot containing the main landmark and synthetic fixture text. SHA-256 of the complete CLI stdout JSON is `fdf4636ea8654c5b7cc3a7dbe96df32b14c242d508cf0e5bff6fbc66f4fe28ce`.

The full stdout, setup receipts, and logs are retained privately at `/data/cc-dec05-v3-task-cli.0f2381b/`; no credentials are included in this repository. An initial setup attempt omitted the control plane's OIDC configuration and was correctly rejected; another used a page server that exited with its shell. The successful run used the documented OIDC settings and a persistent page-server session, then verified the snapshot title and text above.

After the run, the Dex container, browser processes and page server were stopped;
the product session, generated Dex credentials, profile directories and state
files were deleted. All four reserved loopback ports were free at teardown.

This confirms the Linux SDK Task CLI path on the stated source and packaged browser. It does not replace the pending signed-in Mac-to-Linux acceptance run or native package provenance checks.
