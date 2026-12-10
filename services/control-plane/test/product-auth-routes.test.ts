import { describe, expect, test } from "bun:test";
import { DeterministicTestProvider } from "@cloud-chrome/identity";
import { createStandaloneControlPlane } from "../src";

describe("product sign-in routes", () => {
  test("serves the configured auth prefix beside product routes", async () => {
    const seen: string[] = [];
    const instance = createStandaloneControlPlane({
      authToken: "fixture-token",
      hostname: "127.0.0.1",
      port: 0,
      productIdentityProvider: new DeterministicTestProvider(),
      productAuthRoutes: {
        prefix: "/auth",
        async handle(request) {
          const path = new URL(request.url).pathname;
          seen.push(path);
          if (path === "/auth/fail") {
            throw new Error("database unavailable");
          }
          return new Response("ok:" + path);
        }
      }
    });
    try {
      const page = await fetch(new URL("/auth/authorize?flow=x", instance.commandUrl));
      expect(await page.text()).toBe("ok:/auth/authorize");
      const api = await fetch(new URL("/auth/api/sign-in/email", instance.commandUrl), { method: "POST" });
      expect(await api.text()).toBe("ok:/auth/api/sign-in/email");
      const failed = await fetch(new URL("/auth/fail", instance.commandUrl));
      expect(failed.status).toBe(503);
      expect(await failed.json()).toEqual({ errorCode: "RUNTIME_UNAVAILABLE" });
      const lookalike = await fetch(new URL("/authx", instance.commandUrl));
      expect(lookalike.status).not.toBe(200);
      const product = await fetch(new URL("/product/spaces", instance.commandUrl));
      expect(product.status).toBe(403);
      expect(seen).toEqual(["/auth/authorize", "/auth/api/sign-in/email", "/auth/fail"]);
    } finally {
      await instance.stop();
    }
  });

  test("refuses auth routes without a product identity provider", () => {
    expect(() => createStandaloneControlPlane({
      authToken: "fixture-token",
      hostname: "127.0.0.1",
      port: 0,
      productAuthRoutes: { prefix: "/auth", handle: async () => new Response("") }
    })).toThrow("command_server_paths_conflict");
  });
});
