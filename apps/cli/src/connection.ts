import { readProductCredential } from "./product-session";
import { CliArgumentError } from "./main";

export function requiredEnvironment(name: string): string {
  const value = process.env[name];
  if (value === undefined || value.trim().length === 0) {
    throw new CliArgumentError(name + " is required");
  }
  return value;
}

export function commandEndpoint(): URL {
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

export async function commandCredential(endpoint: URL): Promise<string> {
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

