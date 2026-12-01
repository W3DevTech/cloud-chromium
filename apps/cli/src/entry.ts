import { resolve } from "node:path";
import { readProductCredential } from "./product-session";
import { pathToFileURL } from "node:url";
import {
  CloudChromeClient,
  HttpCommandTransport,
  JsonTaskSession,
  JsonTaskStore,
  SpaceHandle
} from "../../../packages/sdk/src";
import { CliArgumentError, main } from "./main";
import type { RunnerScript } from "./run";

function requiredEnvironment(name: string): string {
  const value = process.env[name];
  if (value === undefined || value.trim().length === 0) {
    throw new CliArgumentError(name + " is required");
  }
  return value;
}

function commandEndpoint(): URL {
  let endpoint: URL;
  try {
    endpoint = new URL(requiredEnvironment("CLOUD_CHROME_COMMAND_URL"));
  } catch {
    throw new CliArgumentError("CLOUD_CHROME_COMMAND_URL must be an absolute HTTP(S) command URL");
  }

  const loopback = ["127.0.0.1", "[::1]"].includes(endpoint.hostname);
  if (
    endpoint.username || endpoint.password || endpoint.hash ||
    (endpoint.protocol !== "https:" && !(endpoint.protocol === "http:" && loopback))
  ) {
    throw new CliArgumentError(
      "CLOUD_CHROME_COMMAND_URL requires HTTPS or HTTP on a loopback IP, without embedded credentials or a fragment"
    );
  }
  return endpoint;
}

async function loadLocalScript(specifier: string): Promise<RunnerScript> {
  const url = pathToFileURL(resolve(specifier));
  const script: { default?: unknown } = await import(url.href);
  if (typeof script.default !== "function") {
    throw new CliArgumentError("The local script must default-export a function");
  }
  return script.default as RunnerScript;
}

async function commandCredential(endpoint: URL): Promise<string> {
  const sessionPath = process.env.CLOUD_CHROME_PRODUCT_SESSION_PATH;
  const store = process.env.CLOUD_CHROME_PRODUCT_SESSION_STORE;
  if (store === undefined && sessionPath === undefined) {
    return requiredEnvironment("CLOUD_CHROME_AUTH_TOKEN");
  }
  if ((store !== undefined && (store !== "system" || sessionPath !== undefined)) ||
    process.env.CLOUD_CHROME_AUTH_TOKEN !== undefined || endpoint.pathname !== "/product/commands") {
    throw new CliArgumentError("Select one product session source and use the product command endpoint without an operator token");
  }
  try {
    return await readProductCredential(endpoint, sessionPath === undefined
      ? { kind: "system" } : { kind: "file", path: sessionPath });
  } catch {
    throw new CliArgumentError("Product session is expired, belongs to a different control plane, or cannot be read securely");
  }
}

if (import.meta.main) {
  process.exitCode = await main(process.argv.slice(2), {
    createTask: async (args) => {
      const endpoint = commandEndpoint();
      const token = await commandCredential(endpoint);
      const transport = new HttpCommandTransport({
        endpoint: endpoint.href,
        fetch: (url, init) => fetch(url, {
          ...init,
          headers: { ...init.headers, authorization: "Bearer " + token },
          redirect: "error"
        })
      });
      const client = new CloudChromeClient(transport);
      if (process.env.CLOUD_CHROME_TASK_STATE !== undefined) {
        const store = new JsonTaskStore(requiredEnvironment("CLOUD_CHROME_TASK_STATE"));
        return new JsonTaskSession(client, store).attach(args, args.taskId);
      }
      const space = new SpaceHandle(client, args.spaceId, args.epoch, args.runtimeGeneration);
      return space.attachTask(args.taskId);
    },
    loadScript: loadLocalScript,
    writeStdout: (line) => process.stdout.write(line),
    writeStderr: (line) => process.stderr.write(line)
  });
}
