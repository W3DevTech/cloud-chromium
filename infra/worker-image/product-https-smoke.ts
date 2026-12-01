import assert from "node:assert/strict";
import { chmod, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import process from "node:process";
import { fileURLToPath } from "node:url";

const [workerImage, seccompProfile] = process.argv.slice(2);
assert.ok(workerImage && seccompProfile,
  "Usage: bun infra/worker-image/product-https-smoke.ts IMAGE SECCOMP_PROFILE");
const caddyImage = "caddy@sha256:5f5c8640aae01df9654968d946d8f1a56c497f1dd5c5cda4cf95ab7c14d58648";
const dexImage = "ghcr.io/dexidp/dex@sha256:65b72ca0f4b0bf6d4ada84ec21da8851782563404ac7b8f926923d27ceced9ab";
const seed = "cloud-chromium-product-" + crypto.randomUUID().slice(0, 8);
const directory = await mkdtemp(join(tmpdir(), seed));
const clientNetwork = seed + "-client-net";
const workerNetwork = seed + "-worker-net";
const dex = seed + "-dex";
const proxy = seed + "-proxy";
const client = seed + "-client";
const worker = seed + "-worker";
const volume = seed + "-profiles";
const p = (name: string) => join(directory, name);
const issuer = "https://dex.test:5556/dex";
const redirectUri = "http://127.0.0.1:49152/callback";
const clientScript = fileURLToPath(new URL("./product-https-client.ts", import.meta.url));
const repositoryRoot = fileURLToPath(new URL("../../", import.meta.url));
try {
  generateCert("dex", "dex.test");
  generateCert("worker", "worker.test");
  await writeFile(p("client-cas.pem"),
    (await readFile(p("dex.pem"), "utf8")) + (await readFile(p("worker.pem"), "utf8")),
    { mode: 0o444 });
  const users = await Promise.all(["owner", "guest"].map(async (username) => {
    const password = crypto.randomUUID();
    return {
      username,
      email: username + "@cloud-chromium.invalid",
      password,
      hash: await Bun.password.hash(password, { algorithm: "bcrypt", cost: 10 }),
      userID: crypto.randomUUID()
    };
  }));
  await writeFile(p("credentials.json"),
    JSON.stringify(users.map(({ email, password }) => ({ email, password }))), { mode: 0o444 });
  await writeFile(p("dex.json"), JSON.stringify({
    issuer,
    storage: { type: "memory" },
    web: { https: "0.0.0.0:5556", tlsCert: "/run/fixture/dex.pem", tlsKey: "/run/fixture/dex.key" },
    oauth2: {
      responseTypes: ["code"], skipApprovalScreen: true,
      pkce: { enforce: true, codeChallengeMethodsSupported: ["S256"] }
    },
    staticClients: [{
      id: "cloud-chromium", name: "Cloud Chromium test", public: true, redirectURIs: [redirectUri]
    }],
    enablePasswordDB: true,
    staticPasswords: users.map(({ password: _password, ...user }) => user)
  }), { mode: 0o444 });
  await writeFile(p("operator-token"), crypto.randomUUID() + "\n", { mode: 0o444 });
  await writeFile(p("Caddyfile"), `{
  admin off
  auto_https disable_redirects
}
https://worker.test {
  tls /run/fixture/worker.pem /run/fixture/worker.key
  reverse_proxy 127.0.0.1:8080
}
`);
  await chmod(p("dex.key"), 0o444);

  docker("network", "create", "--internal", clientNetwork);
  docker("network", "create", "--internal", workerNetwork);
  docker("volume", "create", volume);
  docker("create", "--name", dex, "--network", workerNetwork, "--network-alias", "dex.test",
    ...mount("dex.pem", "/run/fixture/dex.pem"),
    ...mount("dex.key", "/run/fixture/dex.key"),
    ...mount("dex.json", "/run/fixture/dex.json"),
    dexImage, "dex", "serve", "/run/fixture/dex.json");
  docker("network", "connect", "--alias", "dex.test", clientNetwork, dex);
  docker("start", dex);

  docker("create", "--name", proxy, "--network", workerNetwork,
    ...mount("Caddyfile", "/etc/caddy/Caddyfile"),
    ...mount("worker.pem", "/run/fixture/worker.pem"),
    ...mount("worker.key", "/run/fixture/worker.key"), caddyImage);
  docker("network", "connect", "--alias", "worker.test", clientNetwork, proxy);
  docker("start", proxy);

  docker("create", "--name", client, "--network", clientNetwork,
    "--mount", "type=bind,src=" + clientScript + ",dst=/app/infra/worker-image/product-https-client.ts,readonly",
    ...sourceMount("packages/sdk/src", "/app/packages/sdk/src"),
    ...sourceMount("apps/cli/src", "/app/apps/cli/src"),
    ...sourceMount("tests/fixtures/a4-task.ts", "/app/tests/fixtures/a4-task.ts"),
    ...mount("credentials.json", "/run/fixture/credentials.json"),
    ...mount("client-cas.pem", "/run/fixture/client-cas.pem"),
    "--env", "NODE_EXTRA_CA_CERTS=/run/fixture/client-cas.pem",
    "--env", "CLOUD_CHROME_TEST_REMOTE_URL=http://127.0.0.1:18888/",
    "--entrypoint", "bun", workerImage, "-e", "setInterval(() => {}, 3_600_000)");
  docker("start", client);

  const owner = clientRun("owner");
  assert.ok(owner.startsWith(issuer + "#"));
  docker("create", "--name", worker, "--init", "--network", "container:" + proxy,
    "--shm-size", "512m", "--security-opt", "no-new-privileges=true",
    "--security-opt", "seccomp=" + seccompProfile,
    "--env", "NODE_EXTRA_CA_CERTS=/run/fixture/dex.pem",
    "--env", "CLOUD_CHROME_CONTROL_HOST=127.0.0.1",
    "--env", "CLOUD_CHROME_OIDC_ISSUER=" + issuer,
    "--env", "CLOUD_CHROME_OIDC_CLIENT_ID=cloud-chromium",
    "--env", "CLOUD_CHROME_OIDC_REDIRECT_URI=" + redirectUri,
    "--env", "CLOUD_CHROME_PRINCIPAL_ID=" + owner,
    "--mount", "type=volume,src=" + volume + ",dst=/var/lib/cloud-chromium",
    ...sourceMount("tests/fixtures", "/opt/test-fixtures"),
    ...mount("operator-token", "/run/secrets/cloud_chrome_auth_token"),
    ...mount("dex.pem", "/run/fixture/dex.pem"), workerImage);
  docker("start", worker);
  docker("exec", "--detach", worker, "bun", "-e",
    'import {serveNativeViewerFixture} from "/opt/test-fixtures/native-viewer-server.ts"; serveNativeViewerFixture(18888);');
  console.log(clientRun("verify"));
  const binds = docker("exec", worker, "bun", "-e", `
    const lines = (await Bun.file("/proc/net/tcp").text()).split("\\n")
      .map(line => line.trim().split(/\\s+/)).filter(x => x[1]?.endsWith(":1F90") && x[3] === "0A");
    console.log(JSON.stringify(lines.map(x => x[1])));
  `);
  assert.deepEqual(JSON.parse(binds), ["0100007F:1F90"]);
  console.log("PASS worker listener remains IPv4 loopback inside the proxy namespace");
} finally {
  for (const name of [worker, client, proxy, dex]) {
    quietDocker("rm", "--force", name);
  }
  quietDocker("network", "rm", clientNetwork, workerNetwork);
  quietDocker("volume", "rm", volume);
  await rm(directory, { recursive: true, force: true });
}

function generateCert(name: string, host: string): void {
  const result = Bun.spawnSync(["openssl", "req", "-new", "-x509", "-newkey",
    "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-days", "1",
    "-subj", "/CN=" + host, "-addext", "subjectAltName=DNS:" + host,
    "-keyout", p(name + ".key"), "-out", p(name + ".pem")], { stdout: "ignore", stderr: "pipe" });
  if (!result.success) {
    throw new Error("OpenSSL fixture certificate generation failed");
  }
}

function mount(name: string, path: string): string[] {
  return ["--mount", "type=bind,src=" + p(name) + ",dst=" + path + ",readonly"];
}

function sourceMount(relativePath: string, destination: string): string[] {
  return ["--mount", "type=bind,src=" + join(repositoryRoot, relativePath) + ",dst=" + destination + ",readonly"];
}

function clientRun(mode: "owner" | "verify"): string {
  return docker("exec", client, "bun", "/app/infra/worker-image/product-https-client.ts", mode);
}

function docker(...args: string[]): string {
  const result = Bun.spawnSync(["docker", ...args], { stdout: "pipe", stderr: "pipe", timeout: 120_000 });
  if (!result.success) {
    // Do not print command arguments or container logs. They include fixture
    // identity configuration and may grow to include auth details.
    const routeError = args[0] === "exec" && args[1] === client
      ? result.stderr.toString().match(/^AssertionError: (\/(?:product|viewer)\/[a-z/-]+ returned an unexpected status|Docker worker CLI Task script failed: [A-Za-z_]+)$/m)?.[1]
      : undefined;
    throw new Error(`Docker ${args[0]} failed: ${result.exitCode ?? "timeout"}` +
      (routeError === undefined ? "" : "\n" + routeError));
  }
  return result.stdout.toString().trim();
}

function quietDocker(...args: string[]): void {
  Bun.spawnSync(["docker", ...args], { stdout: "ignore", stderr: "ignore", timeout: 30_000 });
}
