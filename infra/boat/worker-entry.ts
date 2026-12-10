// Worker entry inside a launcher-managed boat.dev sandbox. start-worker.sh
// runs it. Secrets arrive as files so Chromium children never inherit them.
import { readFile } from "node:fs/promises";
import process from "node:process";
import { runStandaloneServer } from "../../services/control-plane/src/serve";

if (process.getuid?.() === 0) {
  throw new Error("The Chromium worker must not run as root.");
}
process.umask(0o077);
const tokenFile = process.env.CLOUD_CHROME_AUTH_TOKEN_FILE;
if (!tokenFile || process.env.CLOUD_CHROME_AUTH_TOKEN !== undefined) {
  throw new Error("Pass the operator token as CLOUD_CHROME_AUTH_TOKEN_FILE only.");
}
const token = (await readFile(tokenFile, "utf8")).trim();
if (token.length < 32 || /\s/.test(token)) {
  throw new Error("The operator token file must contain one token of at least 32 characters.");
}
delete process.env.CLOUD_CHROME_AUTH_TOKEN_FILE;
await runStandaloneServer({
  ...process.env,
  CLOUD_CHROME_AUTH_TOKEN: token,
  CLOUD_CHROME_RUNTIME: "chromium",
  CLOUD_CHROME_HEADLESS: "true",
  CLOUD_CHROME_NO_SANDBOX: "false",
  CLOUD_CHROME_CONTROL_HOST: "127.0.0.1",
  CLOUD_CHROME_WORKER_LOCATION: "cloud"
});
