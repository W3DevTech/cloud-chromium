import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { StdioServerTransport } from "@modelcontextprotocol/sdk/server/stdio.js";
import { CliArgumentError } from "../main";
import { commandCredential, commandEndpoint } from "../connection";
import { McpToolError } from "./errors";
import { ControlPlane, type AuthorizedFetch } from "./control-plane";
import { LOCAL_COMMAND_URL, LocalConnection } from "./local-connection";
import { MCP_INSTRUCTIONS, MCP_LOCAL_INSTRUCTIONS, MCP_SERVER_NAME, MCP_SERVER_VERSION, registerTools } from "./server";
import { McpSession, type HandBackAnswer, type McpSessionOptions } from "./session";

export const MCP_USAGE = "usage: mcp --local [--browser <id>]\n   or: mcp [--space <id> --epoch <n> --runtime-generation <n>] [--allow-agent-resume]";

export interface McpArguments {
  space?: { spaceId: string; epoch: number; runtimeGeneration: number };
  allowAgentResume: boolean;
  actionTimeoutMs?: number;
  /** Use a browser running on this computer instead of a command endpoint. */
  local?: { browser?: string };
}

function integer(value: string | undefined, name: string): number {
  if (value === undefined || !/^\d+$/.test(value) || !Number.isSafeInteger(Number(value))) {
    throw new CliArgumentError(name + " must be a non-negative integer");
  }
  return Number(value);
}

/** Flags win over the CLOUD_CHROME_SPACE_ID, CLOUD_CHROME_EPOCH and CLOUD_CHROME_RUNTIME_GENERATION variables. */
export function parseMcpArguments(argv: readonly string[], env: NodeJS.ProcessEnv): McpArguments {
  if (argv[0] !== "mcp") throw new CliArgumentError(MCP_USAGE);
  const values = new Map<string, string>();
  let local = env.CLOUD_CHROME_MCP_LOCAL === "1";
  let allowAgentResume = env.CLOUD_CHROME_MCP_ALLOW_AGENT_RESUME === "1";
  for (let index = 1; index < argv.length; index += 1) {
    const key = argv[index];
    if (key === "--allow-agent-resume") {
      allowAgentResume = true;
      continue;
    }
    if (key === "--local") {
      local = true;
      continue;
    }
    const value = argv[index + 1];
    if (key === undefined || !["--space", "--epoch", "--runtime-generation", "--browser"].includes(key) || value === undefined || value.startsWith("--")) {
      throw new CliArgumentError(MCP_USAGE);
    }
    values.set(key.slice(2), value);
    index += 1;
  }
  const spaceId = values.get("space") ?? env.CLOUD_CHROME_SPACE_ID;
  const epoch = values.get("epoch") ?? env.CLOUD_CHROME_EPOCH;
  const generation = values.get("runtime-generation") ?? env.CLOUD_CHROME_RUNTIME_GENERATION;
  const timeout = env.CLOUD_CHROME_MCP_ACTION_TIMEOUT_MS;
  const actionTimeoutMs = timeout === undefined ? undefined : integer(timeout, "CLOUD_CHROME_MCP_ACTION_TIMEOUT_MS");
  const common = { allowAgentResume, ...(actionTimeoutMs === undefined ? {} : { actionTimeoutMs }) };
  if (!local && values.has("browser")) throw new CliArgumentError("--browser needs --local");
  if (local) {
    if (env.CLOUD_CHROME_COMMAND_URL !== undefined || spaceId !== undefined || epoch !== undefined || generation !== undefined) {
      throw new CliArgumentError("--local cannot be combined with CLOUD_CHROME_COMMAND_URL, --space, --epoch or --runtime-generation");
    }
    const browser = values.get("browser") ?? env.CLOUD_CHROME_LOCAL_BROWSER;
    return { ...common, local: browser === undefined ? {} : { browser } };
  }
  if (spaceId === undefined && epoch === undefined && generation === undefined) return common;
  if (spaceId === undefined || spaceId.trim().length === 0) {
    throw new CliArgumentError("A Space needs --space, --epoch and --runtime-generation together");
  }
  return {
    ...common,
    space: { spaceId, epoch: integer(epoch, "epoch"), runtimeGeneration: integer(generation, "runtime-generation") }
  };
}

const HAND_BACK_TIMEOUT_MS = 120_000;

/** Build the MCP server and its session around an authorized fetch; the transport is connected by the caller. */
export function createMcpServer(options: {
  commandUrl: URL;
  authorizedFetch: AuthorizedFetch;
  arguments: McpArguments;
  connection?: LocalConnection;
}): { server: McpServer; session: McpSession } {
  const { connection } = options;
  const server = new McpServer({ name: MCP_SERVER_NAME, version: MCP_SERVER_VERSION },
    { instructions: connection === undefined ? MCP_INSTRUCTIONS : MCP_LOCAL_INSTRUCTIONS });
  if (connection !== undefined) connection.clientName = () => server.server.getClientVersion()?.name ?? "MCP agent";
  const askHandBack: NonNullable<McpSessionOptions["askHandBack"]> = async (message): Promise<HandBackAnswer> => {
    if (server.server.getClientCapabilities()?.elicitation === undefined) return "unsupported";
    try {
      const answer = await server.server.elicitInput({
        message,
        requestedSchema: {
          type: "object",
          properties: { handedBack: { type: "boolean", title: "I am done. Let the agent control the browser again." } },
          required: ["handedBack"]
        }
      }, { timeout: HAND_BACK_TIMEOUT_MS });
      return answer.action === "accept" && answer.content?.handedBack === true ? "accepted" : "declined";
    } catch {
      return "declined";
    }
  };
  const session = new McpSession({
    controlPlane: new ControlPlane(options.commandUrl, options.authorizedFetch, { local: connection !== undefined }),
    ...(connection === undefined ? {} : { connection }),
    authorizedFetch: options.authorizedFetch,
    allowAgentResume: options.arguments.allowAgentResume,
    askHandBack,
    ...(options.arguments.actionTimeoutMs === undefined ? {} : { actionTimeoutMs: options.arguments.actionTimeoutMs }),
    ...(options.arguments.space === undefined ? {} : { explicitSpace: options.arguments.space })
  });
  registerTools(server, session);
  return { server, session };
}

/** The server for the command endpoint and credentials of the environment. */
async function remoteServer(parsed: McpArguments): Promise<{ server: McpServer; target: string }> {
  let endpoint: URL;
  try {
    endpoint = commandEndpoint();
  } catch (error) {
    if (error instanceof Error && process.env.CLOUD_CHROME_COMMAND_URL === undefined) {
      throw new CliArgumentError(error.message + ", or use --local to connect to the browser on this computer");
    }
    throw error;
  }
  let cached: { token: string; at: number } | undefined;
  const authorizedFetch: AuthorizedFetch = async (url, init = {}) => {
    if (cached === undefined || Date.now() - cached.at > 30_000) {
      cached = { token: await commandCredential(endpoint), at: Date.now() };
    }
    return fetch(url, {
      ...init,
      headers: { ...(init.headers as Record<string, string> | undefined), authorization: "Bearer " + cached.token },
      redirect: "error"
    });
  };
  // Fail now, with a clear message, when the credentials cannot be read.
  cached = { token: await commandCredential(endpoint), at: Date.now() };
  return { server: createMcpServer({ commandUrl: endpoint, authorizedFetch, arguments: parsed }).server, target: endpoint.origin };
}

/** The `mcp` command: serve MCP over stdio until the client disconnects. stdout carries only protocol messages. */
export async function runMcpServer(argv: readonly string[], env: NodeJS.ProcessEnv = process.env): Promise<number> {
  let connection: LocalConnection | undefined;
  try {
    const parsed = parseMcpArguments(argv, env);
    let server: McpServer;
    let target: string;
    if (parsed.local === undefined) {
      ({ server, target } = await remoteServer(parsed));
    } else {
      connection = new LocalConnection(parsed.local);
      // Fail now when no browser can be reached. The session, and with it the Space, waits for task_create.
      target = "local browser " + (await connection.find()).browserId;
      server = createMcpServer({
        commandUrl: new URL(LOCAL_COMMAND_URL), authorizedFetch: connection.fetch, arguments: parsed, connection
      }).server;
    }
    process.on("unhandledRejection", (reason) => {
      process.stderr.write("cloudchromium-mcp: unhandled rejection: " + String(reason) + "\n");
    });
    process.on("uncaughtException", (error) => {
      process.stderr.write("cloudchromium-mcp: uncaught exception: " + error.message + "\n");
    });
    let finish!: () => void;
    const closed = new Promise<void>((resolve) => { finish = resolve; });
    server.server.onclose = () => finish();
    await server.connect(new StdioServerTransport());
    process.stderr.write("cloudchromium-mcp: ready (" + target + ")\n");
    process.stdin.once("end", () => finish());
    await closed;
    return 0;
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error);
    process.stderr.write(JSON.stringify({
      status: "failed",
      error: { name: error instanceof Error ? error.name : "Error", message, ...(error instanceof McpToolError && error.recovery ? { recovery: error.recovery } : {}) }
    }) + "\n");
    return error instanceof McpToolError ? 1 : 2;
  } finally {
    connection?.release();
  }
}
