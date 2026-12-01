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
import { CliArgumentError, main, type CliMoveArguments } from "./main";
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
    moveTab: async (args: CliMoveArguments) => {
      const endpoint = commandEndpoint();
      const token = await commandCredential(endpoint);
      const authorizedFetch = (url: string | URL, init: RequestInit = {}) => fetch(url, {
        ...init,
        headers: { ...init.headers, authorization: "Bearer " + token },
        redirect: "error"
      });
      const transferEndpoint = new URL("/transfers", endpoint);
      const previousResponse = await authorizedFetch(
        new URL("/transfers/" + encodeURIComponent(args.transferId), endpoint)
      );
      let replay: Record<string, unknown> | undefined;
      if (previousResponse.status === 200) {
        const previous: unknown = await previousResponse.json();
        if (previous === null || typeof previous !== "object" || Array.isArray(previous)) {
          throw new Error("transfer_receipt_invalid");
        }
        const record = previous as Record<string, unknown>;
        if (record.transferId !== args.transferId || record.sourceSpaceId !== args.sourceSpaceId ||
            record.destinationSpaceId !== args.destinationSpaceId ||
            record.sourceRuntimeGeneration !== args.sourceRuntimeGeneration ||
            (record.destinationRuntimeGeneration !== undefined &&
              record.destinationRuntimeGeneration !== args.destinationRuntimeGeneration)) {
          throw new Error("transfer_id_scope_mismatch");
        }
        // A terminal receipt is authoritative for this stable transfer ID.
        // In particular, do not inspect the now-different selected tab after
        // a successful close; retries must return the original result.
        if (record.phase === "completed" || record.phase === "failed" || record.phase === "cancelled") {
          return record;
        }
        replay = record;
      } else if (previousResponse.status !== 404) {
        const body: unknown = await previousResponse.json().catch(() => undefined);
        throw new Error("transfer_lookup_failed:" + previousResponse.status + ":" + JSON.stringify(body));
      }

      if (args.cancel && replay === undefined) throw new Error("transfer_not_found");
      const source = new SpaceHandle(
        new CloudChromeClient(new HttpCommandTransport({
          endpoint: endpoint.href,
          fetch: authorizedFetch
        })), args.sourceSpaceId, args.sourceEpoch, args.sourceRuntimeGeneration
      );
      let sourcePage: { pageId: string; url: string; transferGeneration: number; sourceDocumentIdentity?: string };
      if (replay !== undefined) {
        if (typeof replay.sourcePageId !== "string" || typeof replay.url !== "string" ||
            typeof replay.sourceTabGeneration !== "number" || !Number.isSafeInteger(replay.sourceTabGeneration)) {
          throw new Error("transfer_receipt_source_invalid");
        }
        sourcePage = {
          pageId: replay.sourcePageId,
          url: replay.url,
          transferGeneration: replay.sourceTabGeneration,
          ...(typeof replay.sourceDocumentIdentity === "string"
            ? { sourceDocumentIdentity: replay.sourceDocumentIdentity } : {})
        };
      } else {
        const receipt = await source.listPages();
        if (receipt.status !== "applied") throw new Error("source_pages_list_failed:" + (receipt.errorCode ?? receipt.status));
        const pages = (receipt.result as { pages?: Array<{
          pageId: string; url: string; active: boolean; lifecycleState: string; transferGeneration?: number;
        }> } | undefined)?.pages;
        if (!Array.isArray(pages)) throw new Error("source_pages_list_invalid");
        const page = args.pageId === undefined
          ? pages.find((candidate) => candidate.active && candidate.lifecycleState === "open")
          : pages.find((candidate) => candidate.pageId === args.pageId && candidate.lifecycleState === "open");
        if (page === undefined) throw new Error("eligible_source_tab_not_found");
        if (!Number.isSafeInteger(page.transferGeneration) || page.transferGeneration === undefined) {
          throw new Error("source_tab_transfer_generation_unavailable");
        }
        sourcePage = { pageId: page.pageId, url: page.url, transferGeneration: page.transferGeneration };
        if (args.pageId === undefined) {
          const confirmation = await source.listPages();
          if (confirmation.status !== "applied") {
            throw new Error("source_pages_recheck_failed:" + (confirmation.errorCode ?? confirmation.status));
          }
          const confirmedPages = (confirmation.result as { pages?: typeof pages } | undefined)?.pages;
          const confirmedActive = confirmedPages?.filter((candidate) =>
            candidate.active && candidate.lifecycleState === "open") ?? [];
          const confirmedPage = confirmedActive[0];
          if (confirmedActive.length !== 1 || confirmedPage === undefined ||
              confirmedPage.pageId !== sourcePage.pageId || confirmedPage.url !== sourcePage.url ||
              confirmedPage.transferGeneration !== sourcePage.transferGeneration) {
            throw new Error("source_tab_selection_changed");
          }
        }
      }

      const response = await authorizedFetch(transferEndpoint, {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({
          transferId: args.transferId,
          ...(args.cancel ? { operation: "cancel" } : {}),
          sourceSpaceId: args.sourceSpaceId,
          sourceEpoch: args.sourceEpoch,
          sourceRuntimeGeneration: args.sourceRuntimeGeneration,
          sourcePageId: sourcePage.pageId,
          sourceTabGeneration: sourcePage.transferGeneration,
          ...(sourcePage.sourceDocumentIdentity === undefined
            ? {} : { sourceDocumentIdentity: sourcePage.sourceDocumentIdentity }),
          destinationSpaceId: args.destinationSpaceId,
          destinationEpoch: args.destinationEpoch,
          destinationRuntimeGeneration: args.destinationRuntimeGeneration,
          url: sourcePage.url,
          deadlineMs: Date.now() + 55_000
        })
      });
      const body: unknown = await response.json().catch(() => undefined);
      if (!response.ok) throw new Error("transfer_request_failed:" + response.status + ":" + JSON.stringify(body));
      return body;
    },
    loadScript: loadLocalScript,
    writeStdout: (line) => process.stdout.write(line),
    writeStderr: (line) => process.stderr.write(line)
  });
}
