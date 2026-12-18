import { IdentityProviderError } from "@cloud-chrome/identity";
import { AUTH_BASE_PATH, type ProductBetterAuth, requireOrigin } from "./better-auth";
import { AUTHORIZE_PATH, type BetterAuthLoginProvider } from "./login-provider";

export const AUTH_ROUTE_PREFIX = "/auth";

export interface ProductAuthRoutesOptions {
  auth: ProductBetterAuth;
  provider: BetterAuthLoginProvider;
  publicOrigin: string;
  signUpOpen: boolean;
  /** Show "Continue with Google"; set only when the auth instance has Google configured. */
  googleEnabled?: boolean;
}

export interface ProductAuthRoutes {
  readonly prefix: string;
  handle(request: Request): Promise<Response>;
}

/**
 * Routes under `/auth`: Better Auth's JSON API at `/auth/api/*` and the
 * sign-in page that approves a pending product login.
 */
export function createProductAuthRoutes(options: ProductAuthRoutesOptions): ProductAuthRoutes {
  const origin = requireOrigin(options.publicOrigin);
  return {
    prefix: AUTH_ROUTE_PREFIX,
    async handle(request: Request): Promise<Response> {
      const path = new URL(request.url).pathname;
      if (path === AUTH_BASE_PATH || path.startsWith(AUTH_BASE_PATH + "/")) {
        return withHeaders(await options.auth.handler(publicRequest(request, origin)), apiHeaders);
      }
      if (path === AUTHORIZE_PATH && request.method === "GET") {
        return authorizePage(request, options);
      }
      if (path === AUTHORIZE_PATH && request.method === "POST") {
        return authorizeDecision(request, options, origin);
      }
      return json({ errorCode: "NOT_FOUND" }, 404);
    }
  };
}

async function authorizePage(request: Request, options: ProductAuthRoutesOptions): Promise<Response> {
  const flowId = new URL(request.url).searchParams.get("flow") ?? "";
  const flow = flowId ? await options.provider.describeFlow(flowId) : undefined;
  const nonce = Buffer.from(crypto.getRandomValues(new Uint8Array(16))).toString("base64");
  if (flow === undefined || flow.approved) {
    return html(renderPage({
      nonce,
      body: `<h1>This sign-in link has expired</h1>
<p class="lede">Return to CloudChromium and choose <strong>Sign in</strong> again.</p>`
    }), nonce, 410);
  }
  const current = await options.auth.api.getSession({ headers: request.headers }).catch(() => null);
  const email = current?.user.email;
  const body = email === undefined
    ? signInForm(options.signUpOpen, options.googleEnabled === true)
    : `<h1>Continue to CloudChromium</h1>
<p class="lede">You are signed in as <strong>${escapeHtml(email)}</strong>.</p>
<div class="actions">
  <button type="button" id="continue" class="primary">Continue</button>
  <button type="button" id="switch" class="quiet">Use another account</button>
</div>
<p class="status" id="status" role="status"></p>`;
  return html(renderPage({ nonce, body, flowId, signedIn: email !== undefined }), nonce, 200);
}

async function authorizeDecision(
  request: Request,
  options: ProductAuthRoutesOptions,
  origin: string
): Promise<Response> {
  if (request.headers.get("origin") !== origin) {
    return json({ errorCode: "NOT_AUTHORIZED", message: "Cross-origin sign-in request" }, 403);
  }
  let input: unknown;
  try {
    input = await request.json();
  } catch {
    return json({ errorCode: "INVALID_ARGUMENT" }, 400);
  }
  const body = typeof input === "object" && input !== null ? input as Record<string, unknown> : {};
  const flowId = typeof body.flow === "string" ? body.flow : "";
  const decision = body.decision;
  try {
    if (decision === "deny") {
      return json({ redirectTo: await options.provider.deny(flowId) });
    }
    if (decision !== "allow") {
      return json({ errorCode: "INVALID_ARGUMENT" }, 400);
    }
    const current = await options.auth.api.getSession({ headers: request.headers }).catch(() => null);
    if (!current) {
      return json({ errorCode: "NOT_AUTHORIZED", message: "Sign in first" }, 401);
    }
    return json({ redirectTo: await options.provider.approve(flowId, current.user.id) });
  } catch (error) {
    if (error instanceof IdentityProviderError) {
      return json({ errorCode: error.code, message: "This sign-in link has expired" }, 410);
    }
    throw error;
  }
}

function signInForm(signUpOpen: boolean, googleEnabled: boolean): string {
  const signUp = signUpOpen
    ? `<p class="switch"><button type="button" id="mode" class="link">Create an account</button></p>`
    : "";
  const google = googleEnabled
    ? `<button type="button" id="google" class="quiet">Continue with Google</button>
<p class="hint">or use your email</p>`
    : "";
  return `<h1 id="title">Sign in to CloudChromium</h1>
<p class="lede" id="lede">Use your CloudChromium account to open your cloud Spaces.</p>
${google}
<form id="form" novalidate>
  <label id="name-row" hidden>Name<input id="name" name="name" autocomplete="name" maxlength="80"></label>
  <label>Email<input id="email" name="email" type="email" autocomplete="username" required maxlength="254"></label>
  <label>Password<input id="password" name="password" type="password" autocomplete="current-password" required minlength="12" maxlength="128"></label>
  <p class="hint" id="hint" hidden>At least 12 characters.</p>
  <button type="submit" class="primary" id="submit">Sign in</button>
</form>
${signUp}
<p class="status" id="status" role="status"></p>
<p class="cancel"><button type="button" id="cancel" class="link">Cancel sign-in</button></p>`;
}

function renderPage(input: { nonce: string; body: string; flowId?: string; signedIn?: boolean }): string {
  const script = input.flowId === undefined ? "" : `<script nonce="${input.nonce}">${clientScript(input.flowId)}</script>`;
  return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="referrer" content="no-referrer">
<title>Sign in · CloudChromium</title>
<style nonce="${input.nonce}">
:root { --bg:#f3f6f8; --card:#fff; --fg:#13212b; --muted:#56656f; --line:#d3dce2; --accent:#0b6e6e; --on-accent:#fff; --bad:#9b2c2c; color-scheme: light dark; }
@media (prefers-color-scheme: dark) { :root { --bg:#0e1a21; --card:#15242d; --fg:#e4ecf0; --muted:#9db0ba; --line:#2b404c; --accent:#5fc4c0; --on-accent:#0e1a21; --bad:#f09a9a; } }
* { box-sizing: border-box; }
body { margin:0; min-height:100vh; display:grid; place-items:center; background:var(--bg); color:var(--fg); font:15px/1.5 system-ui,-apple-system,"Segoe UI",sans-serif; padding:24px 16px; }
main { width:100%; max-width:380px; background:var(--card); border:1px solid var(--line); border-radius:10px; padding:28px 24px; display:flex; flex-direction:column; gap:14px; }
.brand { font-size:12px; letter-spacing:.08em; text-transform:uppercase; color:var(--muted); }
h1 { font-size:21px; margin:0; line-height:1.25; }
.lede { margin:0; color:var(--muted); }
form { display:flex; flex-direction:column; gap:12px; }
label { display:flex; flex-direction:column; gap:4px; font-size:13px; font-weight:600; }
input { font:inherit; font-weight:400; padding:9px 11px; border:1px solid var(--line); border-radius:6px; background:var(--bg); color:var(--fg); }
input:focus-visible, button:focus-visible { outline:2px solid var(--accent); outline-offset:2px; }
.actions { display:flex; flex-direction:column; gap:8px; }
button { font:inherit; cursor:pointer; }
.primary { padding:10px 14px; border:0; border-radius:6px; background:var(--accent); color:var(--on-accent); font-weight:600; }
.primary[disabled] { opacity:.6; cursor:progress; }
.quiet { padding:9px 14px; border:1px solid var(--line); border-radius:6px; background:transparent; color:var(--fg); }
.link { border:0; background:none; padding:0; color:var(--accent); text-decoration:underline; }
.switch, .cancel, .hint { margin:0; font-size:13px; color:var(--muted); }
.status { margin:0; min-height:1.5em; font-size:13px; color:var(--bad); }
</style>
</head>
<body>
<main>
<span class="brand">CloudChromium</span>
${input.body}
</main>
${script}
</body>
</html>`;
}

function clientScript(flowId: string): string {
  return `
const flow = ${JSON.stringify(flowId)};
const api = ${JSON.stringify(AUTH_BASE_PATH)};
const status = document.getElementById("status");
let creating = false;
function say(text) { status.textContent = text; }
async function decide(decision) {
  const response = await fetch(${JSON.stringify(AUTHORIZE_PATH)}, {
    method: "POST", credentials: "same-origin",
    headers: { "content-type": "application/json" },
    body: JSON.stringify({ flow, decision })
  });
  const body = await response.json().catch(() => ({}));
  if (!response.ok || typeof body.redirectTo !== "string") {
    say(body.message || "Sign-in could not be completed. Return to CloudChromium and try again.");
    return;
  }
  location.replace(body.redirectTo);
}
const cancel = document.getElementById("cancel");
if (cancel) cancel.addEventListener("click", () => decide("deny"));
const proceed = document.getElementById("continue");
if (proceed) proceed.addEventListener("click", () => { proceed.disabled = true; decide("allow"); });
const other = document.getElementById("switch");
if (other) other.addEventListener("click", async () => {
  await fetch(api + "/sign-out", { method: "POST", credentials: "same-origin", headers: { "content-type": "application/json" }, body: "{}" });
  location.reload();
});
const google = document.getElementById("google");
if (google) google.addEventListener("click", async () => {
  google.disabled = true; say("");
  const response = await fetch(api + "/sign-in/social", {
    method: "POST", credentials: "same-origin",
    headers: { "content-type": "application/json" },
    body: JSON.stringify({ provider: "google", callbackURL: location.pathname + location.search, errorCallbackURL: location.pathname + location.search })
  });
  const body = await response.json().catch(() => ({}));
  if (!response.ok || typeof body.url !== "string") {
    google.disabled = false;
    say(response.status === 429 ? "Too many attempts. Wait a minute and try again." : "Google sign-in is not available right now.");
    return;
  }
  location.assign(body.url);
});
const mode = document.getElementById("mode");
if (mode) mode.addEventListener("click", () => {
  creating = !creating;
  document.getElementById("name-row").hidden = !creating;
  document.getElementById("hint").hidden = !creating;
  document.getElementById("title").textContent = creating ? "Create your CloudChromium account" : "Sign in to CloudChromium";
  document.getElementById("submit").textContent = creating ? "Create account" : "Sign in";
  document.getElementById("password").autocomplete = creating ? "new-password" : "current-password";
  mode.textContent = creating ? "I already have an account" : "Create an account";
  say("");
});
const form = document.getElementById("form");
if (form) form.addEventListener("submit", async (event) => {
  event.preventDefault();
  const submit = document.getElementById("submit");
  const email = document.getElementById("email").value.trim();
  const password = document.getElementById("password").value;
  const name = document.getElementById("name").value.trim() || email.split("@")[0];
  if (!email || password.length < 12) { say("Enter your email and a password of at least 12 characters."); return; }
  submit.disabled = true; say("");
  const response = await fetch(api + (creating ? "/sign-up/email" : "/sign-in/email"), {
    method: "POST", credentials: "same-origin",
    headers: { "content-type": "application/json" },
    body: JSON.stringify(creating ? { email, password, name } : { email, password })
  });
  if (!response.ok) {
    const body = await response.json().catch(() => ({}));
    submit.disabled = false;
    if (response.status === 429) say("Too many attempts. Wait a minute and try again.");
    else if (creating) say(body.message || "The account could not be created.");
    else say("The email or password is incorrect.");
    return;
  }
  await decide("allow");
  submit.disabled = false;
});
`;
}

/** Rebuild the request on the public origin so Better Auth sees what the browser sent. */
function publicRequest(request: Request, origin: string): Request {
  const url = new URL(request.url);
  const target = new URL(url.pathname + url.search, origin);
  return new Request(target, request);
}

const apiHeaders = { "cache-control": "no-store", "x-content-type-options": "nosniff" };

function withHeaders(response: Response, headers: Record<string, string>): Response {
  const next = new Response(response.body, response);
  for (const [key, value] of Object.entries(headers)) {
    next.headers.set(key, value);
  }
  return next;
}

function html(body: string, nonce: string, status: number): Response {
  return new Response(body, {
    status,
    headers: {
      "content-type": "text/html; charset=utf-8",
      "cache-control": "no-store",
      "referrer-policy": "no-referrer",
      "x-content-type-options": "nosniff",
      "x-frame-options": "DENY",
      "content-security-policy": [
        "default-src 'none'",
        `script-src 'nonce-${nonce}'`,
        `style-src 'nonce-${nonce}'`,
        "connect-src 'self'",
        "form-action 'none'",
        "frame-ancestors 'none'",
        "base-uri 'none'"
      ].join("; ")
    }
  });
}

function json(value: unknown, status = 200): Response {
  return new Response(JSON.stringify(value), {
    status,
    headers: { "content-type": "application/json", ...apiHeaders }
  });
}

function escapeHtml(value: string): string {
  return value.replace(/[&<>"']/g, (char) => ({
    "&": "&amp;", "<": "&lt;", ">": "&gt;", "\"": "&quot;", "'": "&#39;"
  })[char]!);
}
