// A loopback control plane for the MCP tests, with a real local CloudChromium when a browser
// binary is given and the in-memory fixture runtime otherwise, plus an MCP client that talks
// to `bun apps/cli/src/entry.ts mcp` over stdio. Nothing here reaches outside this machine.
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { ElicitRequestSchema, type CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import {
  CloudChromeClient, HttpCommandTransport, SpaceHandle
} from "../../packages/sdk/src";
import { ControlPlane } from "../../apps/cli/src/mcp/control-plane";
import { McpSession } from "../../apps/cli/src/mcp/session";
import {
  createStandaloneControlPlaneAsync,
  LocalNativeFixture,
  type ChromiumRuntimeFactory,
  type StandaloneControlPlane
} from "../../services/control-plane/src";

export const cliEntry = fileURLToPath(new URL("../../apps/cli/src/entry.ts", import.meta.url));

/** The browser the tests drive: set CLOUD_CHROME_TEST_CHROME_BINARY (bun run test:mcp does). */
export const browserBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

const fixtureRuntime: ChromiumRuntimeFactory = async (config) => {
  const fixture = new LocalNativeFixture();
  return {
    cdpPort: 21_000,
    userDataDir: config.userDataDir,
    async apply(command) {
      if (fixture.page(command.spaceId, "page-1") === undefined) {
        fixture.seedPage({ spaceId: command.spaceId, pageId: "page-1" });
      }
      return fixture.apply(command);
    },
    async stop() {}
  };
};

export interface McpHarness {
  plane: StandaloneControlPlane;
  /** The person: drives the Space directly, outside any task, like someone using the browser. */
  person: SpaceHandle;
  stop(): Promise<void>;
}

export async function startMcpHarness(options: { browser?: string } = {}): Promise<McpHarness> {
  const root = await mkdtemp(join(tmpdir(), "cloud-chromium-mcp-"));
  const plane = await createStandaloneControlPlaneAsync({
    authToken: crypto.randomUUID(),
    runtime: "chromium",
    hostname: "127.0.0.1",
    port: 0,
    userDataRoot: join(root, "profiles"),
    noSandbox: true,
    ...(options.browser === undefined
      ? { runtimeFactory: fixtureRuntime }
      : { chromeBinary: options.browser, startupTimeoutMs: 30_000 })
  });
  const transport = new HttpCommandTransport({
    endpoint: plane.commandUrl.href,
    fetch: (url, init) => fetch(url, { ...init, headers: { ...init.headers, authorization: "Bearer " + plane.authToken } })
  });
  return {
    plane,
    person: new SpaceHandle(new CloudChromeClient(transport), plane.spaceId, plane.epoch, plane.runtimeGeneration),
    stop: async () => {
      await plane.stop().catch(() => undefined);
      await rm(root, { recursive: true, force: true });
    }
  };
}

export interface McpConnection {
  client: Client;
  stderr(): string;
  close(): Promise<void>;
  /** Calls a tool and returns its text, failing the test with the tool's message when it is an error. */
  call(name: string, args?: Record<string, unknown>): Promise<CallToolResult & { text: string; data: Record<string, any> }>;
}

export interface ConnectOptions {
  /** Answer to the hand-back confirmation prompt; undefined means the client does not support prompts. */
  elicitation?: "accept" | "decline";
  args?: string[];
  env?: Record<string, string | undefined>;
}

/** Spawns the CLI's MCP server as a child process and connects an MCP client over stdio. */
export async function connectMcp(harness: McpHarness, options: ConnectOptions = {}): Promise<McpConnection> {
  const env: Record<string, string> = { PATH: process.env.PATH ?? "" };
  const fixed: Record<string, string | undefined> = {
    CLOUD_CHROME_COMMAND_URL: harness.plane.commandUrl.href,
    CLOUD_CHROME_AUTH_TOKEN: harness.plane.authToken,
    ...options.env
  };
  for (const [key, value] of Object.entries(fixed)) if (value !== undefined) env[key] = value;
  const transport = new StdioClientTransport({
    command: process.execPath,
    args: [cliEntry, "mcp", ...(options.args ?? [])],
    env,
    stderr: "pipe"
  });
  let errors = "";
  transport.stderr?.on("data", (chunk: Buffer) => { errors += chunk.toString(); });
  const client = new Client(
    { name: "cloudchromium-test-client", version: "1.0.0" },
    { capabilities: options.elicitation === undefined ? {} : { elicitation: {} } }
  );
  if (options.elicitation !== undefined) {
    const answer = options.elicitation;
    client.setRequestHandler(ElicitRequestSchema, async () =>
      answer === "accept" ? { action: "accept", content: { handedBack: true } } : { action: "decline" });
  }
  await client.connect(transport);
  return {
    client,
    stderr: () => errors,
    close: () => client.close(),
    call: async (name, args = {}) => {
      const result = await client.callTool({ name, arguments: args }) as CallToolResult;
      const content = result.content as Array<{ type: string; text?: string }>;
      const text = content.filter((part) => part.type === "text").map((part) => part.text).join("\n");
      return { ...result, text, data: (result.structuredContent ?? {}) as Record<string, any> };
    }
  };
}

/** An MCP session wired to the harness without a child process: the SDK path the tools use. */
export async function sessionFor(
  harness: McpHarness,
  extra: Partial<ConstructorParameters<typeof McpSession>[0]> = {}
): Promise<McpSession> {
  const authorizedFetch = (url: string | URL, init: RequestInit = {}) => fetch(url, {
    ...init,
    headers: { ...(init.headers as Record<string, string> | undefined), authorization: "Bearer " + harness.plane.authToken }
  });
  return new McpSession({
    controlPlane: new ControlPlane(harness.plane.commandUrl, authorizedFetch),
    authorizedFetch,
    ...extra
  });
}
