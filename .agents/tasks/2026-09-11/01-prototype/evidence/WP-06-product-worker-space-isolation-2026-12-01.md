# Product HTTPS worker Space isolation and replacement

On December 1, 2026 the approved x86_64 Linux host ran the public checkout
at 32680c1 with the client, fixture and smoke harness changes accompanying
this record. The fork worker image was
`sha256:f98223d687b1807b7f085a5356785c07e67f20aab96d8c83c36986d6bf73469a`.
The worker ran as its non-root image user with Chromium sandboxing enabled.

The owner used the HTTPS product API to open a second Space alongside the
first. Both visited the same cookie origin. The first signed into fixture
account C, the second initially saw no account and then signed into D. The
first still saw C. A second product user was denied permission to stop D.
The owner obtained a worker token and used it successfully before restarting
D. D's new generation rejected the old token with HTTP 409 and
`RUNTIME_REPLACED`. D still saw account D and C still saw account C.

Run from the public root, passing the installed fork image and the Docker
browser seccomp profile described in the worker setup instructions:

```sh
bun infra/worker-image/product-https-smoke.ts IMAGE SECCOMP_PROFILE
```

The command exited 0 with all five checks passing. [Redacted output](wp06-worker-product-https-2026-11-30/two-space-isolation.log).
The first development attempt exceeded a ten-second request timeout. The
next attempt expected 403 for a replaced generation and observed 409.
The final test checks the documented error code and a bounded runtime
startup deadline. Both client and worker ran on Linux for this result.

## Wrong-profile attachment rejection on December 3

On December 3, 2026, the approved Linux machine verified that swapping two
stopped Spaces’ profile directories caused the worker to reject both open
requests before launch. The first run used the existing December 1 image.
The second used artifact `15699631693` from [Linux build 47049699028](https://github.com/W3DevTech/cloud-chromium/actions/runs/47049699028).
Its `SHA256SUMS` manifest verified successfully. Its provenance records fork
gitlink `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`, outer revision
`25f712da719f712a6071ab8825cb9d4185435f2c`, and GN `2561 (0625da07ece7)`.
Running `sha256sum /opt/browser/chrome` inside the resulting image returned
`65538d1ec85307a8189252b354f0a9f7feee4141d835fe7315a991259cd5c6f2`,
matching the hosted browser executable.

The disposable image used the unique tag
`cloud-chromium-worker:volume-proof-47049699028-20261203` and image ID
`sha256:8050d9a60bda569f41b2aa4e98abcc190e7ee27ca5ef168e705ccf3b0210db2e`.
It was built from public checkout `787a048787e8c20f40e7f6e6073515422d5d533a`
with changes to the rendering test and its sandbox helper, both outside the Docker build inputs.

```sh
docker --host=unix:///var/run/docker.sock buildx build --load --build-context browser=/data/cc-hosted-worker-render.5azUbU -f infra/worker-image/Dockerfile -t cloud-chromium-worker:volume-proof-47049699028-20261203 .
```

```sh
DOCKER_HOST=unix:///var/run/docker.sock bun infra/worker-image/smoke.ts cloud-chromium-worker:volume-proof-47049699028-20261203 /tmp/cloud-chromium-oci-seccomp-v1.64.1.json
```

The smoke exited 0. Both swapped profile directories were rejected through the
real worker launch endpoint with HTTP 400 / `INVALID_ARGUMENT` before Chrome
launch. Worker authentication, sandbox-enabled launches, exclusive volume
use, SIGKILL replacement, and stale authority checks also passed. The smoke exchanged directories on one disposable Docker volume.
Provider-level mount identity and cross-host volume fencing remain unverified.

## Distinct named profile volumes across cold worker starts

On December 3, 2026, the approved Linux machine ran the new
`infra/worker-image/profile-volume-attachment-smoke.ts` against the same
verified package image: `cloud-chromium-worker:volume-proof-47049699028-20261203`,
ID `sha256:8050d9a60bda569f41b2aa4e98abcc190e7ee27ca5ef168e705ccf3b0210db2e`.
The image contains Chromium 155.0.8052.0 with SHA-256
`65538d1ec85307a8189252b354f0a9f7feee4141d835fe7315a991259cd5c6f2`.
The final harness had Git blob `b4538b0855cd09ba58f154fdd671cc1a66541358`
on checkout `6377bf79be311f23bc61a2f759a33c4e4781dabf`. It ran against the
image built from artifact `15699631693` using this command.

```sh
DOCKER_HOST=unix:///var/run/docker.sock bun infra/worker-image/profile-volume-attachment-smoke.ts cloud-chromium-worker:volume-proof-47049699028-20261203 /tmp/cloud-chromium-oci-seccomp-v1.64.1.json
```

The successful run created three volumes under the unique prefix
`cloud-chromium-profile-volume-452844da-2405-48cd-b3fd-efda630fdb9d`.
The state volume held the same standalone control-plane registry and tab checkpoints across each cold
worker replacement. The other two named volumes were mounted directly at
their corresponding per-Space profile paths. The harness initialized those
empty test volumes to UID 1000 and mode 0700 to match the worker user's
directory requirements.

The actual worker first opened both Spaces using matching mounts. Each visited
the same fixture origin and retained separate cookie plus localStorage
identity (`A:A` and `B:B`). After both runtimes were stopped, the worker
container was removed and cold-started against the same state volume with the
profile mounts exchanged. Both open requests returned HTTP 400 /
`INVALID_ARGUMENT`; inspection found zero launched Chromium browser
processes. The container was removed again and cold-started with the original
mounts. Both saved Spaces reopened and still reported their own `A:A` and
`B:B` account state. The command exited 0 and printed:

```text
PASS both distinct named profile volumes opened with their matching Space bindings
PASS both exchanged named volumes were rejected before browser launch
PASS restoring the original named volumes reopened both saved Spaces
```

The first execution of this harness, before it initialized the fresh profile
volumes, failed at baseline open with HTTP 400 `INVALID_ARGUMENT` because the
new named-volume mount presented a root-owned profile directory. The harness
now prepares only its fresh disposable volumes with the worker UID before use;
a later attempt exceeded the container hostname length limit. A short worker hostname
allowed the final baseline, swap and recovery checks to pass. This checks distinct
local Docker volume attachments and profile identity fencing through the
product worker across cold starts. Provider mount semantics, cross-host
exclusive attachment, and provider-level fencing remain untested.

The hosted Ubuntu acceptance job now repeats this check after its rendering
comparison and uploads `worker-profile-volumes` with the tested revision,
browser digest and results. On December 3 the approved Linux machine ran
the shell step extracted from workflow blob `173c8ba7626a243cda1a2c89659d1e617c561171`
in a clean export of `a6544e6f2afc27606c9d2d912adcd549946b777d`.
The step built a new container image, matched the browser digest to the
verified Linux package, and passed all three mount checks (exit 0).
Execution on the hosted Ubuntu runner still awaits the paired Mac run.

## Worker location labels

With the deployment changes at public revision 334d8f3, the approved host
built `cloud-chromium-worker:cloud-location-dec01` from the public Dockerfile
and the already staged Linux fork bundle. The image ID was
`sha256:b571a0ae6bfca78009998fc03671d76ae54804435b5a8bac2922fe12a96f145f`.
The build verified its browser manifest and reported Chromium 155.0.8052.0.

```sh
docker --host=unix:///var/run/docker.sock buildx build --load \
  --build-context browser=/tmp/cloud-chromium-fork-worker-20261201 \
  -f infra/worker-image/Dockerfile -t cloud-chromium-worker:cloud-location-dec01 .
```

Using this image and the client checks in the accompanying commit,
`bun infra/worker-image/product-https-smoke.ts cloud-chromium-worker:cloud-location-dec01 /tmp/cloud-chromium-oci-seccomp-v1.64.1.json`
exited 0. The signed-in owner received `location: cloud` for the initial
Space, for a second Space created via the product API, and after reopening
the second worker runtime. Cookies, lease takeover, WSS closure, old
worker-token rejection and HTTPS SDK actions all passed. [Run output](wp06-worker-product-https-2026-11-30/cloud-location.log).

### Hosted Ubuntu named-volume replay

On December 4 UTC a GitHub-hosted Ubuntu 24.04 runner at diagnostic revision `c04f440e6e7eb662599167f922c9c40da9cec072` retrieved official worker artifact 15699631693 from run 47049699028. Its ZIP checksum, original bundle manifest and packaged browser checksum passed. The runner executed the production named-volume step verbatim, building the worker image from that bundle and rechecking the browser inside the image. Matching volumes opened, swapped volumes were rejected before browser launch, and restoring each Space’s own volume recovered its cookie and local storage. The step and job exited 0. [Hosted job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47235105947/job/144712024147).

The approved Linux machine independently downloaded the [two-file report](https://github.com/W3DevTech/cloud-chromium/actions/runs/47235105947/artifacts/15788376624), verified its ZIP SHA-256 `5b1eb46f4d5197e7d21a7a579d55ac40c1fb02aa4bb3033024838c0b82d833ea` against GitHub and checked the reported revision, browser SHA and all three passing assertions. Two earlier attempts stopped in the diagnostic wrapper, first on an unsupported option to the download command and then on an unset report variable. The final replay used the original production shell step and separate download evidence. [Download failure](https://github.com/W3DevTech/cloud-chromium/actions/runs/47234213827/job/144708904456) · [Wrapper failure](https://github.com/W3DevTech/cloud-chromium/actions/runs/47234378257/job/144709473824).
