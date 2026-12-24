// Build the golden snapshot that the launcher creates user sandboxes from.
//
//   BOAT_API_KEY_FILE=~/.boat-key bun infra/boat/build-golden.ts <git-revision> [snapshot-name]
//   BOAT_API_KEY_FILE=~/.boat-key bun infra/boat/build-golden.ts --working-tree [snapshot-name]
//
// It creates a temporary sandbox, installs Google Chrome and this repository
// at the given revision (fetched from GitHub) or as in the local working tree
// (for testing unpushed changes; only the runtime directories are sent), saves the sandbox as a named snapshot with no worker
// running and no profiles, then deletes the temporary sandbox. Set the name
// as CLOUD_CHROME_GOLDEN_SNAPSHOT on the launcher. Saving under an existing
// name replaces it; sandboxes already created keep their own disks.
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";

const [revision, name = "cloudchromium-golden"] = process.argv.slice(2);
const keyFile = process.env.BOAT_API_KEY_FILE;
const workingTree = revision === "--working-tree";
if (!revision || (!workingTree && !/^[0-9a-f]{40}$/.test(revision)) || !keyFile || !/^[a-z0-9-]{3,64}$/.test(name)) {
  console.error("usage: BOAT_API_KEY_FILE=<file> build-golden.ts <full-40-char-commit>|--working-tree [snapshot-name]");
  process.exit(2);
}
const key = (await readFile(keyFile, "utf8")).trim();
const repository = process.env.CLOUD_CHROME_REPOSITORY ?? "https://github.com/W3DevTech/cloud-chromium.git";
const api = "https://boat.dev/api/v1";

async function boat(method: string, path: string, body?: unknown, headers: Record<string, string> = {}): Promise<any> {
  const response = await fetch(api + path, {
    method,
    headers: { authorization: "Bearer " + key, "content-type": "application/json", ...headers },
    ...(body === undefined ? {} : { body: JSON.stringify(body) }),
    signal: AbortSignal.timeout(660_000)
  });
  const text = await response.text();
  if (!response.ok) throw new Error(method + " " + path + " -> " + response.status + " " + text.slice(0, 300));
  return text ? JSON.parse(text) : undefined;
}

async function run(id: string, command: string, stdin?: string): Promise<void> {
  const result = await boat("POST", "/sandboxes/" + id + "/commands",
    { command, timeoutSeconds: 600, ...(stdin === undefined ? {} : { stdin }) });
  if (result.exitCode !== 0) {
    throw new Error("command failed (" + result.exitCode + "): " + command.slice(0, 80) + "\n" +
      String(result.stderr ?? "").slice(-2000));
  }
}

const started = Date.now();
const log = (step: string) => console.log(JSON.stringify({ step, seconds: Math.round((Date.now() - started) / 1000) }));
const created = await boat("POST", "/sandboxes", {
  type: "small", noEnv: true, ttlSeconds: 3600, labels: { app: "cloudchromium", role: "golden-build" }
});
const id: string = created.sandbox.id;
log("created " + id);
try {
  for (let i = 0; ; i += 1) {
    const state = (await boat("GET", "/sandboxes/" + id)).sandbox.state;
    if (["ready", "idle", "running"].includes(state)) break;
    if (state === "error" || i > 180) throw new Error("sandbox did not become ready: " + state);
    await Bun.sleep(1_000);
  }
  log("ready");
  await run(id, "command -v google-chrome || (curl -fsSL -o /tmp/chrome.deb " +
    "https://dl.google.com/linux/direct/google-chrome-stable_current_amd64.deb && " +
    "sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q /tmp/chrome.deb && rm /tmp/chrome.deb)");
  log("chrome");
  if (workingTree) {
    const root = fileURLToPath(new URL("../..", import.meta.url));
    const tar = Bun.spawnSync(["tar", "czf", "-", "--exclude=node_modules", "--exclude=*.local.md", "--exclude=.env*",
      "package.json", "tsconfig.base.json", "tsconfig.json", "SKILL.md", "apps/site/package.json", "apps/cli/package.json",
      "packages", "services", "infra"], { cwd: root });
    if (tar.exitCode !== 0) throw new Error("tar failed: " + tar.stderr.toString());
    await run(id, "set -e; rm -rf ~/cc; mkdir -p ~/cc; base64 -d | tar xzf - -C ~/cc", tar.stdout.toString("base64"));
  } else {
    await run(id, "set -e; rm -rf ~/cc; git init -q ~/cc; cd ~/cc; git remote add origin " + repository +
      "; git fetch -q --depth 1 origin " + revision + "; git checkout -q FETCH_HEAD");
  }
  await run(id, "set -e; cd ~/cc; bun install --production --filter @cloud-chrome/control-plane >/dev/null; test -x infra/boat/start-worker.sh");
  log("repository");
  // The snapshot must hold no worker, profiles or secrets.
  await run(id, "pkill -f '[w]orker-entry[.]ts' || true; rm -rf ~/state; google-chrome --version");
  const saved = await boat("POST", "/saved-snapshots", { sandboxId: id, name });
  log("saving " + (saved?.snapshot?.status ?? ""));
  for (let i = 0; ; i += 1) {
    const status = (await boat("GET", "/saved-snapshots/" + name)).snapshot?.status;
    if (status === "ready") break;
    if (status === "failed" || i > 600) throw new Error("snapshot did not save: " + status);
    await Bun.sleep(2_000);
  }
  log("snapshot " + name + " ready");
} finally {
  await boat("DELETE", "/sandboxes/" + id, undefined, { "x-ascii-confirm-delete": id })
    .then(() => log("deleted " + id), (error) => console.error("delete " + id + " failed: " + error));
}
