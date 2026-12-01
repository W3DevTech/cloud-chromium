import { readFile } from "node:fs/promises";
import process from "node:process";
import { runStandaloneServer } from "../../services/control-plane/src/serve";

if (process.getuid?.() === 0) {
  throw new Error("The Chromium worker must run as its non-root image user.");
}
process.umask(0o077);

const tokenFile = "/run/secrets/cloud_chrome_auth_token";
const token = (await readFile(tokenFile, "utf8").catch(() => {
  throw new Error("Mount a readable control-plane token at " + tokenFile);
})).trim();
if (token.length === 0 || /\s/.test(token)) {
  throw new Error("The control-plane token file must contain one nonempty token.");
}

// Feed the token to the server configuration rather than passing it to
// browser child processes through the operating system environment.
delete process.env.CLOUD_CHROME_AUTH_TOKEN;
await runStandaloneServer({
  ...process.env,
  CLOUD_CHROME_AUTH_TOKEN: token,
  CLOUD_CHROME_RUNTIME: "chromium",
  CLOUD_CHROME_HEADLESS: "true",
  CLOUD_CHROME_NO_SANDBOX: "false"
});
