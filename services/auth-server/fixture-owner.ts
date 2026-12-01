import { OpenIdLoginProvider } from "../../packages/identity/src";
import { authorizeDex, dexCallback, redirectUri, type FixtureLogin } from "../../tests/fixtures/dex-login";

const [issuerValue, path] = process.argv.slice(2);
if (!issuerValue || !path) {
  throw new Error("Expected the local issuer URL and fixture credentials path");
}
const issuer = new URL(issuerValue);
if (issuer.protocol !== "https:" || issuer.hostname !== "127.0.0.1" || issuer.pathname !== "/dex") {
  throw new Error("The owner fixture requires the local Dex issuer");
}
const logins = await Bun.file(path).json() as FixtureLogin[];
if (!Array.isArray(logins) || typeof logins[0]?.email !== "string" || typeof logins[0].password !== "string") {
  throw new Error("The owner fixture account is missing");
}
let provider: OpenIdLoginProvider | undefined;
for (let attempt = 0; attempt < 40 && provider === undefined; attempt++) {
  try {
    provider = await OpenIdLoginProvider.discover({ issuer, clientId: "cloud-chromium", redirectUri });
  } catch {
    await Bun.sleep(250);
  }
}
if (provider === undefined) {
  throw new Error("The local Dex issuer did not become ready");
}
const start = await provider.beginLogin({ redirectUri: redirectUri.href });
const user = await provider.completeLogin(dexCallback(start, await authorizeDex(start, logins[0], issuer)));
await provider.revokeSession(user.sessionId);
console.log(user.subjectId);
