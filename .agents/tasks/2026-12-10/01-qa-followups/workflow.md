# Workflow: haiku launchers driving opencode `aistack/coding-go`

Not started. Run only when the user says so. Requires the user's explicit workflow opt-in at that time (the Workflow tool is gated on it).

## Design

- Every step is a **haiku** agent. A haiku agent does no coding. Its only job is to start one `opencode run` in a given worktree with model `aistack/coding-go`, wait for it, and report the exit status, the final message and the changed-file list.
- The coding is done by the opencode subagent. The orchestrator script verifies the result with commands, not by trusting the report.
- Per the user's rule, everything happens on `main` in one checkout: **no branches, no worktrees, no pull requests**. The opencode run uses `--dir` pointing at that checkout. Each item ends with one commit on `main`.
- Because the checkout is shared, the orchestrator runs one opencode run at a time per file set. Only the site item (`apps/site`) may overlap with a native item, and commits/pushes are serialized with `git pull --rebase` first.
- A pre-flight step stops the workflow if the working tree is dirty with unrelated changes or if local `main` has diverged from `origin/main` (see README prerequisite).
- Pushing to `origin/main` triggers CI, and a tag triggers a release. Each push is a gate: the workflow pushes only the commit it just verified, and never tags or releases.

## Launch command (checked against `opencode run --help`)

```sh
opencode run \
  --model aistack/coding-go \
  --dir "$REPO" \
  --title "QA-0N" \
  --file "$REPO/.agents/tasks/2026-12-10/01-qa-followups/items/QA-0N-*.md" \
  --file "$REPO/AGENTS.md" \
  "Implement the attached item. Follow AGENTS.md. Do not touch files outside the item's scope. Record evidence as the item requires. Stop and report if blocked." \
  > "$LOGDIR/QA-0N.log" 2>&1
```

Notes:

- `aistack/coding-go` is defined in the local opencode config (provider `aistack`, model `coding-go`). `opencode models` lists it. The key lives in that config; never copy it into prompts, logs or evidence.
- Do not pass `--auto` unless the user approves it; without it permission prompts can stall a headless run. If a run stalls, the launcher reports "blocked" with the last log lines.
- Use `--format json` if the orchestrator needs machine-readable events.

## Order

```text
QA-06 (site)  ──────────────────────────────────────────────┐ parallel, independent
QA-01 ─▶ QA-02 ─▶ QA-03 ─▶ QA-04 ─▶ QA-05 ─────────────────┘
        (serial: all edit scripts/chromium/macos-source.patch)
```

After each native item: run `git apply --check` of the regenerated patch against the pinned revision, then the outer checks from `AGENTS.md`:

```sh
bun install
bun test ./packages/contracts/test ./services/control-plane/test ./tests/integration
bun run test:integration
bun run typecheck
```

Native acceptance (icon, Cmd+T, titles, first-run) needs a macOS build via `macos-fork-build.yml` or `mac-linux-acceptance.yml`; the workflow ends by dispatching that build, it does not claim those items done on Linux evidence.

## Script outline (for the Workflow tool, written when approved)

```js
export const meta = {
  name: 'cloudchromium-qa-followups',
  description: 'Haiku launchers run opencode aistack/coding-go per QA item',
  phases: [{ title: 'Site' }, { title: 'Native' }, { title: 'Verify' }],
}
// Every agent(...) call uses model: 'haiku' and a prompt that only
// (1) creates the worktree, (2) runs the opencode command above,
// (3) returns { exitCode, changedFiles, tail }.
// Native items run in a for-loop (serial); the site item runs in parallel with it.
// A separate haiku step per item runs the verification commands and returns raw output.
```

## Gates where the workflow must stop and ask the user

- QA-06 needs the `VERCEL_TOKEN` repository secret and DNS for the domain (README decisions 4 and 5).
- QA-05 and QA-03 decisions are already made (README decisions 1 and 2).
- Before pushing to `main`, creating a release tag or deploying to production. No pull requests are opened. Nothing in this workflow publishes on its own.
- Before the workflow starts: the user's explicit "start" and the answer to the README prerequisite about `main`.
- If an opencode run exits non-zero twice for the same item, stop that item and report rather than retrying indefinitely.

## Output expected per item

One commit on `main` with the change, the regenerated patch (native items), an `evidence/` file following `AGENTS.md`, and a `status.md` edit that matches the evidence. Unverified macOS behaviour is listed as unverified.
