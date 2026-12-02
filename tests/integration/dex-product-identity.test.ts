import { signInThroughFixture } from "../fixtures/cli-sign-in";
import { chmod, mkdtemp, rm, stat } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { execFileSync } from "node:child_process";
import { expect, test } from "bun:test";
import { OpenIdLoginProvider, type LoginStart, type ProductSession } from "../../packages/identity/src";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src";

import { authorizeDex as authorize, dexCallback as callback, redirectUri, type FixtureLogin } from "../fixtures/dex-login";

const issuerUrl = process.env.CLOUD_CHROME_TEST_DEX_ISSUER;
const credentialsPath = process.env.CLOUD_CHROME_TEST_DEX_CREDENTIALS;
const chrome = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;


test.skipIf(!issuerUrl || !credentialsPath || !chrome)("real Dex PKCE sessions enforce product Space membership and logout independently of Chromium site state", async () => {
  const issuer = new URL(issuerUrl!);
  const credentials = await Bun.file(credentialsPath!).json() as FixtureLogin[];
  const provider = await OpenIdLoginProvider.discover({
    issuer, clientId: "cloud-chromium", redirectUri
  });
  const ownerStart = await provider.beginLogin({ redirectUri: redirectUri.href });
  const owner = await provider.completeLogin(callback(ownerStart, await authorize(ownerStart, credentials[0]!, issuer)));
  provider.revokeSession(owner.sessionId);
  const root = await mkdtemp(join(tmpdir(), "cloud-chromium-product-"));
  const website = Bun.serve({
    hostname: "127.0.0.1", port: 0,
    fetch(request) {
      const path = new URL(request.url).pathname;
      if (path === "/frame-form" || path === "/embedded") {
        const html = path === "/frame-form" ? '<iframe id="embedded" src="/embedded"></iframe>'
          : `<input aria-label="Message"><button onclick="parent.document.title=document.querySelector('input').value">Send</button>`;
        return new Response(html, { headers: { "content-type": "text/html" } });
      }
      if (path === "/agent-observer-one" || path === "/agent-observer-two") {
        const label = path === "/agent-observer-one" ? "Agent observer one" : "Agent observer two";
        return new Response(`<!doctype html><title>${label}</title><body style="background:${
          path.endsWith("one") ? "#f00" : "#00f"};color:white;font-size:48px">${label}</body>`, {
          headers: { "content-type": "text/html" }
        });
      }
      const account = path === "/login-b" ? "B" : path === "/login-a" ? "A" : undefined;
      const cookie = request.headers.get("cookie") ?? "";
      const title = account ?? (cookie.includes("website-account=B") ? "B"
        : cookie.includes("website-account=A") ? "A" : "none");
      return new Response("<title>Website account " + title + "</title>", {
        headers: { "content-type": "text/html", ...(account === undefined ? {}
          : { "set-cookie": "website-account=" + account + "; Path=/; HttpOnly; SameSite=Lax" }) }
      });
    }
  });
  let gateway: ReturnType<typeof Bun.serve> | undefined;
  let ownerObserverSocket: WebSocket | undefined;
  let logoutObserverSocket: WebSocket | undefined;
  let server: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
  try {
    const authorization = crypto.randomUUID();
    server = await createStandaloneControlPlaneAsync({
      runtime: "chromium", hostname: "127.0.0.1", port: 0, authToken: authorization,
      principalId: owner.subjectId, chromeBinary: chrome, userDataRoot: root, noSandbox: true,
      productIdentityProvider: provider, workerLocation: "cloud"
    });
    const request = (path: string, body?: unknown, session?: string) => fetch(new URL(path, server!.commandUrl), {
      method: body === undefined ? "GET" : "POST",
      headers: {
        ...(body === undefined ? {} : { "content-type": "application/json" }),
        ...(session === undefined ? {} : { authorization: "Bearer " + session })
      },
      body: body === undefined ? undefined : JSON.stringify(
        body !== null && typeof body === "object" && "protocolVersion" in body
          ? { ...body, deadlineMs: Date.now() + 15_000 } : body
      )
    });
    const login = async (user: FixtureLogin) => {
      const started = await request("/product/login/start", { redirectUri: redirectUri.href });
      expect(started.status).toBe(201);
      const flow = await started.json() as LoginStart;
      const input = callback(flow, await authorize(flow, user, issuer));
      const completed = await request("/product/login/complete", input);
      expect(completed.status).toBe(201);
      const session = await completed.json() as ProductSession;
      expect((await request("/product/login/complete", input)).status).toBe(400);
      return session;
    };
    const cert = join(root, "gateway.crt");
    const key = join(root, "gateway.key");
    execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
      "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
      "-keyout", key, "-out", cert], { stdio: "ignore" });
    gateway = Bun.serve({
      hostname: "127.0.0.1", port: 0, tls: { cert: Bun.file(cert), key: Bun.file(key) },
      fetch(req) {
        const upstream = new URL(new URL(req.url).pathname, server!.commandUrl);
        return fetch(upstream, { method: req.method, headers: req.headers, body: req.body, redirect: "error" });
      }
    });
    const httpsCommand = new URL("/product/commands", gateway.url);
    const credentialsFile = join(root, "product-session.json");
    const signInViaBrowser = (destination: string) =>
      signInThroughFixture(httpsCommand, destination, credentials[0]!, issuer, cert);
    await signInViaBrowser(credentialsFile);
    expect((await stat(credentialsFile)).mode & 0o777).toBe(0o600);
    const { session: alice } = await Bun.file(credentialsFile).json() as { session: ProductSession };
    const bob = await login(credentials[1]!);
    expect(alice.subjectId).toBe(owner.subjectId);
    expect(bob.subjectId).not.toBe(alice.subjectId);
    expect(await (await request("/product/spaces", undefined, bob.sessionId)).json()).toEqual([]);
    expect(await (await request("/product/spaces", undefined, alice.sessionId)).json())
      .toMatchObject([{ id: server.spaceId, location: "cloud" }]);
    expect((await request("/product/spaces", undefined, authorization)).status).toBe(403);
    expect((await fetch(new URL("/product/spaces", server.commandUrl), {
      headers: { cookie: "session=" + alice.sessionId }
    })).status).toBe(403);
    const command = {
      protocolVersion: "v1", requestId: "product-read", method: "pages.list", params: {},
      spaceId: server.spaceId, expectedEpoch: server.epoch,
      expectedRuntimeGeneration: server.runtimeGeneration
    };
    expect(await (await request("/product/commands", command, alice.sessionId)).json())
      .toMatchObject({ status: "applied", result: { pages: [{ pageId: server.pageId }] } });
    const ownerTask = await (await request("/product/commands", {
      ...command, requestId: "owner-task", method: "task.create"
    }, alice.sessionId)).json() as { result: { task: { id: string } } };
    const cliScript = join(root, "observe.ts");
    // The script returns only the Task ID and a receipt status.
    await Bun.write(cliScript, `export default async task => ({
      id: task.taskId,
      status: (await task.page(${JSON.stringify(server.pageId)}).snapshot()).status
    });`);
    const runCli = async (systemStore = false) => {
      const { CLOUD_CHROME_AUTH_TOKEN: _operator, CLOUD_CHROME_TASK_STATE: _state, ...environment } = process.env;
      const child = Bun.spawn([
        process.execPath, "--no-env-file", "apps/cli/src/entry.ts", "run",
        "--space", server!.spaceId, "--task", ownerTask.result.task.id,
        "--epoch", String(server!.epoch), "--runtime-generation", String(server!.runtimeGeneration), cliScript
      ], { env: { ...environment,
        NODE_EXTRA_CA_CERTS: cert, CLOUD_CHROME_COMMAND_URL: httpsCommand.href,
        CLOUD_CHROME_PRODUCT_SESSION_PATH: systemStore ? undefined : credentialsFile,
        CLOUD_CHROME_PRODUCT_SESSION_STORE: systemStore ? "system" : undefined
      }, stdout: "pipe", stderr: "pipe" });
      const [code, result] = await Promise.all([child.exited, new Response(child.stdout).text()]);
      return { code, result };
    };
    const cli = await runCli();
    expect(cli.code).toBe(0);
    expect(JSON.parse(cli.result)).toMatchObject({
      status: "completed", value: { id: ownerTask.result.task.id, status: "applied" }
    });
    if (process.env.CLOUD_CHROME_TEST_SYSTEM_STORE === "1") {
      try {
        await signInViaBrowser("--system-store");
        const stored = await runCli(true);
        expect(stored.code).toBe(0);
        expect(JSON.parse(stored.result)).toMatchObject({
          status: "completed", value: { id: ownerTask.result.task.id, status: "applied" }
        });
      } finally {
        await Bun.secrets.delete({ service: "Cloud Chromium product sessions", name: httpsCommand.origin });
      }
    }
    await chmod(credentialsFile, 0o640);
    expect((await runCli()).code).toBe(2);
    await chmod(credentialsFile, 0o600);
    expect((await request("/product/commands", command, bob.sessionId)).status).toBe(403);
    expect((await request("/product/spaces/create", {}, bob.sessionId)).status).toBe(403);
    const additional = await request("/product/spaces/create", {}, alice.sessionId);
    expect(additional.status).toBe(201);
    const { spaceId: workerSpace } = await additional.json() as { spaceId: string };
    expect(await (await request("/product/spaces", undefined, alice.sessionId)).json())
      .toEqual(expect.arrayContaining([
        expect.objectContaining({ id: server.spaceId, location: "cloud" }),
        expect.objectContaining({ id: workerSpace, location: "cloud" })
      ]));
    const openedSpace = await request("/product/runtime", { spaceId: workerSpace, action: "open" }, alice.sessionId);
    expect(openedSpace.status).toBe(200);
    const { runtimeGeneration, lease } = await openedSpace.json() as {
      runtimeGeneration: number; lease: { epoch: number };
    };
    const agentGrant = { operation: "grant-agent", spaceId: workerSpace, subjectId: bob.subjectId };
    expect((await request("/product/membership", agentGrant, bob.sessionId)).status).toBe(403);
    expect((await request("/viewer/session", {
      ...command, spaceId: workerSpace, requestId: "unmembered-viewer", method: "page.stream",
      pageId: server.pageId
    }, bob.sessionId)).status).toBe(403);
    expect((await request("/product/membership", agentGrant, alice.sessionId)).status).toBe(200);
    const delegate = {
      ...agentGrant, operation: "delegate", expectedEpoch: lease.epoch, expectedRuntimeGeneration: runtimeGeneration
    };
    const delegated = await request("/product/control", delegate, alice.sessionId);
    expect(delegated.status).toBe(200);
    const { epoch: agentEpoch } = await delegated.json() as { epoch: number };
    const agentCommand = {
      ...command, spaceId: workerSpace, requestId: "agent-pages",
      expectedEpoch: agentEpoch, expectedRuntimeGeneration: runtimeGeneration
    };
    const [human, agent] = await Promise.all([
      request("/product/commands", { ...command, requestId: "human-pages" }, alice.sessionId),
      request("/product/commands", agentCommand, bob.sessionId)
    ]);
    expect(await human.json()).toMatchObject({ status: "applied" });
    expect(await agent.json()).toMatchObject({ status: "applied" });
    const createdTask = await request("/product/commands", {
      ...agentCommand, requestId: "product-task", method: "task.create"
    }, bob.sessionId);
    const task = await createdTask.json() as { result?: { task: { id: string } } };
    expect(task.result?.task.id).toBeTruthy();
    expect(await (await request("/product/commands", {
      ...agentCommand, requestId: "product-task-pages", taskId: task.result!.task.id
    }, bob.sessionId)).json()).toMatchObject({ status: "applied" });
    expect((await request("/product/control", delegate, alice.sessionId)).status).toBe(409);
    const agentGoto = await request("/product/commands", {
      ...agentCommand, requestId: crypto.randomUUID(), method: "page.goto", pageId: server.pageId,
      params: { url: new URL("/frame-form", website.url).href }
    }, bob.sessionId);
    expect((await agentGoto.json()).status).toBe("applied");
    const firstObserverPage = await request("/product/commands", {
      ...agentCommand, requestId: "agent-observer-first-page", method: "page.goto",
      pageId: server.pageId, params: { url: new URL("/agent-observer-one", website.url).href }
    }, bob.sessionId);
    expect((await firstObserverPage.json()).status).toBe("applied");
    const ownerObserverScope = {
      ...agentCommand, requestId: "owner-agent-observer-state", method: "page.viewer_state",
      pageId: server.pageId, params: {}
    };
    const ownerObserverState = await request("/viewer/command", ownerObserverScope, alice.sessionId);
    expect(await ownerObserverState.json()).toMatchObject({
      status: "applied", result: { canControl: false }
    });
    expect(await (await request("/viewer/command", {
      ...ownerObserverScope, requestId: "owner-agent-observer-input", method: "page.viewer_input",
      params: { type: "click", x: 0.5, y: 0.5 }
    }, alice.sessionId)).json()).toMatchObject({ status: "failed", errorCode: "NOT_AUTHORIZED" });
    expect(await (await request("/viewer/command", {
      ...ownerObserverScope, requestId: "owner-agent-observer-other-page", pageId: "other-page"
    }, alice.sessionId)).json()).toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
    for (const [path, method, params] of [
      ["/product/commands", "pages.list", {}],
      ["/product/commands", "page.snapshot", {}],
      ["/product/commands", "page.goto", { url: new URL("/agent-observer-two", website.url).href }],
      ["/viewer/command", "page.viewer_clipboard", { operation: "copy" }],
      ["/viewer/command", "page.viewer_file_upload", { fileName: "fixture.txt", data: "dGVzdA==" }],
    ] as const) {
      expect(await (await request(path, {
        ...agentCommand, requestId: `owner-observer-denied-${method}`, method,
        pageId: server.pageId, params
      }, alice.sessionId)).json()).toMatchObject({ status: "failed", errorCode: "NOT_AUTHORIZED" });
    }
    const ownerViewer = await request("/viewer/session", {
      ...agentCommand, requestId: "owner-agent-observer-stream", method: "page.stream",
      pageId: server.pageId, params: {}
    }, alice.sessionId);
    expect(ownerViewer.status).toBe(201);
    expect(await (await request("/viewer/session", {
      ...agentCommand, requestId: "owner-agent-observer-other-page-stream", method: "page.stream",
      pageId: "other-page", params: {}
    }, alice.sessionId)).json()).toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
    const ownerGrant = await ownerViewer.json() as { ticket: string; grant: {
      subjectId: string; capabilities: string[];
    } };
    expect(ownerGrant.grant).toMatchObject({
      subjectId: alice.subjectId, capabilities: ["observe", "view"]
    });
    ownerObserverSocket = new WebSocket(server.viewerWebSocketUrl, "cloud-chrome.viewer." + ownerGrant.ticket);
    ownerObserverSocket.binaryType = "arraybuffer";
    const ownerFrames: Uint8Array[] = [];
    const ownerFrame = () => new Promise<Uint8Array>((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error("Owner observer did not receive a JPEG frame")), 8_000);
      const onMessage = ({ data }: MessageEvent) => {
        if (data instanceof ArrayBuffer && new DataView(data).getUint16(0) === 0xffd8) {
          clearTimeout(timer);
          ownerObserverSocket!.removeEventListener("message", onMessage);
          const bytes = new Uint8Array(data);
          ownerFrames.push(bytes);
          resolve(bytes);
        }
      };
      ownerObserverSocket!.addEventListener("message", onMessage);
    });
    const ownerClosed = new Promise<number>((resolve) => {
      ownerObserverSocket!.addEventListener("close", (event) => resolve(event.code), { once: true });
    });
    const beforeNavigationFrame = await ownerFrame();
    const changedPage = await request("/product/commands", {
      ...agentCommand, requestId: "agent-observer-visible-update", method: "page.goto",
      pageId: server.pageId, params: { url: new URL("/agent-observer-two", website.url).href }
    }, bob.sessionId);
    expect(await changedPage.json()).toMatchObject({ status: "applied" });
    const changedPages = await request("/product/commands", {
      ...agentCommand, requestId: "agent-observer-visible-list"
    }, bob.sessionId);
    expect(await changedPages.json()).toMatchObject({
      result: { pages: [expect.objectContaining({ pageId: server.pageId, title: "Agent observer two" })] }
    });
    let updatedFrame: Uint8Array | undefined;
    for (let frameNumber = 0; frameNumber < 10; frameNumber++) {
      const candidate = await ownerFrame();
      if (Buffer.compare(Buffer.from(beforeNavigationFrame), Buffer.from(candidate)) !== 0) {
        updatedFrame = candidate;
        break;
      }
    }
    expect(updatedFrame).toBeDefined();
    expect(ownerFrames.length).toBeGreaterThanOrEqual(2);
    const logoutObserver = await login(credentials[0]!);
    const logoutTicketResponse = await request("/viewer/session", {
      ...agentCommand, requestId: "owner-logout-observer-stream", method: "page.stream",
      pageId: server.pageId, params: {}
    }, logoutObserver.sessionId);
    expect(logoutTicketResponse.status).toBe(201);
    const logoutTicket = await logoutTicketResponse.json() as { ticket: string };
    logoutObserverSocket = new WebSocket(server.viewerWebSocketUrl,
      "cloud-chrome.viewer." + logoutTicket.ticket);
    logoutObserverSocket.binaryType = "arraybuffer";
    await new Promise<void>((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error("Second owner observer got no frame")), 8_000);
      logoutObserverSocket!.addEventListener("message", ({ data }: MessageEvent) => {
        if (data instanceof ArrayBuffer && new DataView(data).getUint16(0) === 0xffd8) {
          clearTimeout(timer);
          resolve();
        }
      });
    });
    const logoutObserverClosed = new Promise<number>((resolve) => {
      logoutObserverSocket!.addEventListener("close", (event) => resolve(event.code), { once: true });
    });
    expect((await request("/product/logout", {}, logoutObserver.sessionId)).status).toBe(200);
    expect(await Promise.race([logoutObserverClosed, Bun.sleep(6_000).then(() => 0)])).toBe(1012);
    expect(await (await request("/product/commands", {
      ...agentCommand, requestId: "agent-observer-frame-restore", method: "page.goto",
      pageId: server.pageId, params: { url: new URL("/frame-form", website.url).href }
    }, bob.sessionId)).json()).toMatchObject({ status: "applied" });
    const agentPages = await (await request("/product/commands", {
      ...agentCommand, requestId: crypto.randomUUID()
    }, bob.sessionId)).json();
    const frameDocument = agentPages.result.pages.find((page: { pageId: string }) => page.pageId === server!.pageId);
    expect(frameDocument).toBeDefined();
    const agentFrame = async (epoch: number, method: string, params: Record<string, string>) =>
      (await request("/product/commands", {
        ...agentCommand, requestId: crypto.randomUUID(), expectedEpoch: epoch, method, params,
        pageId: frameDocument.pageId, expectedDocumentGeneration: frameDocument.documentGeneration
      }, bob.sessionId)).json();
    const observeAgentField = async (epoch: number) => {
      const observed = await agentFrame(epoch, "page.frame_snapshot", { selector: "#embedded" });
      expect(observed.status).toBe("applied");
      const field = observed.result.nodes.find((node: { label: string }) => node.label === "Message");
      expect(typeof field?.ref).toBe("string");
      return field.ref as string;
    };
    const priorField = await observeAgentField(agentEpoch);
    const takenOver = await request("/product/control", {
      ...delegate, operation: "takeover", expectedEpoch: agentEpoch
    }, alice.sessionId);
    expect(takenOver.status).toBe(200);
    expect(await Promise.race([ownerClosed, Bun.sleep(6_000).then(() => 0)])).toBe(1012);
    expect(await takenOver.json()).toMatchObject({ holder: "human", epoch: agentEpoch + 1 });
    expect(await (await request("/product/commands", {
      ...agentCommand, requestId: "interrupted-agent-task", expectedEpoch: agentEpoch + 1,
      method: "task.get", taskId: task.result!.task.id
    }, alice.sessionId)).json()).toMatchObject({ result: { task: { state: "interrupted" } } });
    expect(await (await request("/product/commands", agentCommand, bob.sessionId)).json())
      .toMatchObject({ status: "failed", errorCode: "NOT_AUTHORIZED" });
    expect(await (await request("/product/commands", { ...command, requestId: "human-after" }, alice.sessionId)).json())
      .toMatchObject({ status: "applied" });
    const delegatedAgain = await request("/product/control", { ...delegate, expectedEpoch: agentEpoch + 1 }, alice.sessionId);
    expect(delegatedAgain.status).toBe(200);
    const { epoch: secondAgentEpoch } = await delegatedAgain.json() as { epoch: number };
    expect(await agentFrame(secondAgentEpoch, "page.frame_fill", { ref: priorField, value: "old observation" }))
      .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
    const refreshedField = await observeAgentField(secondAgentEpoch);
    expect(refreshedField).not.toBe(priorField);
    expect((await agentFrame(secondAgentEpoch, "page.frame_fill", { ref: refreshedField, value: "new observation" })).status)
      .toBe("applied");
    const secondAgentCommand = { ...agentCommand, requestId: "before-removal", expectedEpoch: secondAgentEpoch };
    const issuedForAgent = await request("/product/worker-tokens", {
      spaceId: workerSpace, runtimeGeneration, operation: "pages.list"
    }, bob.sessionId);
    expect(issuedForAgent.status).toBe(201);
    const { token: agentWorkerToken } = await issuedForAgent.json() as { token: string };
    const activeTask = await (await request("/product/commands", {
      ...secondAgentCommand, method: "task.create"
    }, bob.sessionId)).json() as { result: { task: { id: string } } };
    const agentViewer = await request("/viewer/session", {
      ...secondAgentCommand, requestId: "before-removal-viewer", method: "page.stream", pageId: server.pageId
    }, bob.sessionId);
    expect(agentViewer.status).toBe(201);
    const { ticket: agentTicket } = await agentViewer.json() as { ticket: string };
    const agentSocket = new WebSocket(server.viewerWebSocketUrl, "cloud-chrome.viewer." + agentTicket);
    agentSocket.binaryType = "arraybuffer";
    const closed = new Promise<number>((resolve) => {
      agentSocket.addEventListener("close", (event) => resolve(event.code), { once: true });
    });
    try {
      await new Promise<void>((resolve, reject) => {
        const timeout = setTimeout(() => reject(new Error("Agent viewer did not receive a JPEG")), 8_000);
        agentSocket.onmessage = ({ data }) => {
          if (data instanceof ArrayBuffer && new DataView(data).getUint16(0) === 0xffd8) {
            clearTimeout(timeout);
            resolve();
          }
        };
      });
      expect((await request("/product/membership", {
        ...agentGrant, operation: "revoke"
      }, alice.sessionId)).status).toBe(200);
      expect(await Promise.race([closed, Bun.sleep(6_000).then(() => 0)])).toBe(1012);
    } finally {
      agentSocket.close();
    }
    expect(await (await request("/product/spaces", undefined, bob.sessionId)).json()).toEqual([]);

    expect((await request("/product/membership", agentGrant, alice.sessionId)).status).toBe(200);
    expect(await (await request("/product/commands", {
      ...secondAgentCommand, requestId: "after-readmission"
    }, bob.sessionId)).json()).toMatchObject({ status: "failed", errorCode: "LEASE_STALE" });
    expect((await request("/product/worker-command", {
      ...secondAgentCommand, requestId: "worker-after-readmission"
    }, agentWorkerToken)).status).toBe(403);
    const recovered = await request("/product/control", {
      ...delegate, operation: "takeover", expectedEpoch: secondAgentEpoch
    }, alice.sessionId);
    expect(recovered.status).toBe(200);
    const { epoch: recoveredEpoch } = await recovered.json() as { epoch: number };
    const destinationCommand = { ...agentCommand, expectedEpoch: recoveredEpoch };
    expect(await (await request("/product/commands", {
      ...destinationCommand, requestId: "task-after-removal", method: "task.get",
      taskId: activeTask.result.task.id
    }, alice.sessionId)).json()).toMatchObject({ result: { task: { state: "interrupted" } } });
    expect((await request("/product/membership", {
      ...agentGrant, operation: "revoke"
    }, alice.sessionId)).status).toBe(200);

    const product = async (input: unknown): Promise<unknown> => {
      const res = await request("/product/commands", input, alice.sessionId);
      const receipt = await res.json() as { status: string; result?: unknown; errorCode?: string };
      expect(receipt.status, receipt.errorCode).toBe("applied");
      return receipt.result;
    };
    const goto = async (scope: typeof command, path: string) => product({
      ...scope, method: "page.goto", requestId: crypto.randomUUID(), pageId: server!.pageId,
      params: { url: new URL(path, website.url).href }
    });
    await goto(command, "/frame-form");
    const pageList = () => product({ ...command, requestId: crypto.randomUUID() }) as Promise<{
      pages: { pageId: string; documentGeneration: number; title: string }[];
    }>;
    const framePage = (await pageList()).pages.find((page) => page.pageId === server!.pageId)!;
    const frameAction = (method: string, params: Record<string, string>) => ({
      ...command, requestId: crypto.randomUUID(), method, pageId: framePage.pageId,
      expectedDocumentGeneration: framePage.documentGeneration, params
    });
    const readFrame = frameAction("page.frame_snapshot", { selector: "#embedded" });
    expect((await request("/product/commands", readFrame, bob.sessionId)).status).toBe(403);
    const frame = await product(readFrame) as { nodes: { ref: string; label: string }[] };
    const field = frame.nodes.find((node) => node.label === "Message")!;
    const submit = frame.nodes.find((node) => node.label === "Send")!;
    await product(frameAction("page.frame_fill", { ref: field.ref, value: "Product frame submitted" }));
    await product(frameAction("page.frame_click", { ref: submit.ref }));
    expect((await pageList()).pages[0]?.title).toBe("Product frame submitted");

    await goto(command, "/login-a");
    await goto(destinationCommand, "/login-b");
    await goto(command, "/account");
    await product({ ...command, requestId: "move-spare", method: "pages.create" });
    const sourcePages = await product({ ...command, requestId: "move-source" }) as { pages: {
      pageId: string; transferGeneration: number; title: string;
    }[] };
    const sourcePage = sourcePages.pages.find((page) => page.pageId === server!.pageId)!;
    expect(sourcePage.title).toBe("Website account A");
    const move = {
      transferId: "dex-owner-url-move", sourceSpaceId: server.spaceId, sourcePageId: server.pageId,
      sourceRuntimeGeneration: server.runtimeGeneration, sourceTabGeneration: sourcePage.transferGeneration,
      sourceEpoch: server.epoch, destinationSpaceId: workerSpace, destinationRuntimeGeneration: runtimeGeneration,
      destinationEpoch: recoveredEpoch, url: new URL("/account", website.url).href, deadlineMs: Date.now() + 20_000
    };
    expect((await request("/transfers", move, bob.sessionId)).status).toBe(404);
    const moved = await request("/transfers", move, alice.sessionId);
    expect(moved.status).toBe(200);
    const transfer = await moved.json() as {
      phase: string;
      destinationTabId: string;
      sourceDocumentIdentity?: string;
      result: {
        outcome: string;
        sourceClosed: boolean;
        sourceRetained: boolean;
        partial: boolean;
        reason?: string;
      };
    };
    const atomicCloseAvailable = typeof transfer.sourceDocumentIdentity === "string";
    if (process.env.CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE === "1") {
      expect(atomicCloseAvailable).toBe(true);
    }
    expect(transfer).toMatchObject(atomicCloseAvailable
      ? { phase: "completed", result: { outcome: "completed", sourceClosed: true, sourceRetained: false, partial: false } }
      : { phase: "failed", result: { outcome: "partial", sourceClosed: false, sourceRetained: true,
          partial: true, reason: "REF_STALE" } });
    const destinationPages = await product({ ...destinationCommand, requestId: "move-destination" }) as {
      pages: { pageId: string; title: string }[];
    };
    expect(destinationPages.pages.find((page) => page.pageId === transfer.destinationTabId)?.title)
      .toBe("Website account B");
    if (!atomicCloseAvailable) {
      expect((await pageList()).pages.some((page) => page.pageId === server!.pageId)).toBe(true);
    }
    expect((await request("/transfers/dex-owner-url-move", undefined, alice.sessionId)).status).toBe(200);
    expect((await request("/transfers/dex-owner-url-move", undefined, bob.sessionId)).status).toBe(404);
    const preflight = await fetch(new URL("/product/spaces", server.commandUrl), {
      method: "OPTIONS",
      headers: { origin: "chrome://cloud-chrome-remote", "access-control-request-method": "GET" }
    });
    expect(preflight.headers.get("access-control-allow-origin")).toBe("chrome://cloud-chrome-remote");
    expect((await request("/product/commands", { ...command, method: "page.evaluate" }, alice.sessionId)).status)
      .toBe(400);
    const scope = { spaceId: server.spaceId, runtimeGeneration: server.runtimeGeneration, operation: "pages.list" };
    expect((await request("/product/worker-tokens", scope, bob.sessionId)).status).toBe(403);
    const issued = await request("/product/worker-tokens", scope, alice.sessionId);
    expect(issued.status).toBe(201);
    const workerCredential = await issued.json() as { token: string; claims: Record<string, unknown> };
    expect(Object.hasOwn(workerCredential.claims, "sessionId")).toBe(false);
    expect(JSON.stringify(workerCredential).includes(alice.sessionId)).toBe(false);
    const { token } = workerCredential;
    expect(token).not.toBe(alice.sessionId);
    expect(await (await request("/product/worker-command", { ...command, requestId: "worker-1" }, token)).json())
      .toMatchObject({ status: "applied" });
    expect((await request("/product/worker-command", { ...command, method: "page.goto" }, token)).status).toBe(403);
    expect((await request("/product/worker-command", { ...command, spaceId: "foreign" }, token)).status).toBe(403);
    expect((await request("/product/spaces", undefined, token)).status).toBe(403);
    const viewer = { ...destinationCommand, method: "page.stream", requestId: "product-viewer",
      pageId: transfer.destinationTabId };
    expect((await request("/viewer/session", viewer, bob.sessionId)).status).toBe(403);
    const viewerResponse = await request("/viewer/session", viewer, alice.sessionId);
    expect(viewerResponse.status).toBe(201);
    const viewing = await viewerResponse.json() as { ticket: string; grant: { subjectId: string } };
    expect(viewing.grant.subjectId).toBe(alice.subjectId);
    expect((await request("/product/logout", {}, alice.sessionId)).status).toBe(200);
    expect((await request("/product/commands", command, alice.sessionId)).status).toBe(403);
    expect((await request("/product/worker-command", { ...command, requestId: "worker-1" }, token)).status).toBe(403);
    const opened = await new Promise<boolean>((resolve, reject) => {
      const socket = new WebSocket(server!.viewerWebSocketUrl, "cloud-chrome.viewer." + viewing.ticket);
      const timer = setTimeout(() => {
        socket.close();
        reject(new Error("Revoked viewer upgrade did not finish"));
      }, 5_000);
      socket.addEventListener("open", () => {
        clearTimeout(timer);
        socket.close();
        resolve(true);
      }, { once: true });
      socket.addEventListener("error", () => {
        clearTimeout(timer);
        resolve(false);
      }, { once: true });
    });
    expect(opened).toBe(false);
  } finally {
    ownerObserverSocket?.close();
    logoutObserverSocket?.close();
    gateway?.stop(true);
    await server?.stop();
    website.stop(true);
    await rm(root, { recursive: true, force: true });
  }
}, 60_000);
