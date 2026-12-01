import { saveProductSession } from "../../apps/cli/src/product-session";
import { isAbsolute } from "node:path";
import { startLoopbackLogin } from "./loopback-login";

const [server, output, redirect = "http://127.0.0.1:49152/callback"] = process.argv.slice(2);
if (!server || !output || (output !== "--system-store" && !isAbsolute(output))) {
  console.error("Usage: bun services/auth-server/sign-in.ts <control-url> <--system-store|new-absolute-session-path> [redirect-uri]");
  process.exitCode = 2;
} else {
  try {
    const control = new URL(server);
    const login = await startLoopbackLogin(control, new URL(redirect));
    console.log(login.authorizationUrl.href);
    const session = await login.session;
    await saveProductSession(control, session, output === "--system-store"
      ? { kind: "system" } : { kind: "file", path: output });
    console.log("Product session saved.");
  } catch {
    console.error("Could not sign in or save the session. Check the issuer, loopback callback and output file.");
    process.exitCode = 1;
  }
}
