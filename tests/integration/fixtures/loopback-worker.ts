import { fileURLToPath } from "node:url";

const workerEntry = fileURLToPath(new URL("../../../services/control-plane/src/serve-entry.ts", import.meta.url));

export interface LoopbackWorkerConnection {
  commandUrl: string;
  authToken: string;
  spaceId: string;
  epoch: number;
  runtimeGeneration: number;
}

export async function startLoopbackChromiumWorker(userDataRoot: string, binary: string): Promise<{
  connection: LoopbackWorkerConnection;
  pid: number;
  stop(): Promise<void>;
}> {
  const authToken = crypto.randomUUID();
  const child = Bun.spawn([process.execPath, workerEntry], {
    stdout: "pipe",
    stderr: "pipe",
    env: {
      PATH: process.env.PATH,
      CLOUD_CHROME_AUTH_TOKEN: authToken,
      CLOUD_CHROME_CONTROL_HOST: "127.0.0.1",
      CLOUD_CHROME_CONTROL_PORT: "0",
      CLOUD_CHROME_RUNTIME: "chromium",
      CLOUD_CHROME_SPACE_ID: "worker-space",
      CLOUD_CHROME_CHROME_BINARY: binary,
      CLOUD_CHROME_USER_DATA_ROOT: userDataRoot,
      CLOUD_CHROME_NO_SANDBOX: "true"
    }
  });
  const stderr = new Response(child.stderr).text();
  const stop = async () => {
    child.kill();
    const timeout = setTimeout(() => child.kill(9), 6_000);
    try {
      await child.exited;
    } finally {
      clearTimeout(timeout);
    }
  };
  const reader = child.stdout.getReader();
  const timeout = setTimeout(() => child.kill(), 25_000);
  try {
    const decoder = new TextDecoder();
    let line = "";
    while (!line.includes("\n")) {
      const chunk = await reader.read();
      if (chunk.done) {
        throw new Error("Loopback worker exited before readiness: " + await stderr);
      }
      line += decoder.decode(chunk.value, { stream: true });
    }
    return {
      connection: { ...JSON.parse(line.slice(0, line.indexOf("\n"))), authToken },
      pid: child.pid,
      stop
    };
  } catch (error) {
    await stop();
    throw error;
  } finally {
    reader.releaseLock();
    clearTimeout(timeout);
  }
}
