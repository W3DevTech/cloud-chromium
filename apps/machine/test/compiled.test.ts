// The compiled program as it ships, with its real Tailscale calls answered by a
// stand-in that says Tailscale is off, so that it never listens anywhere.
import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { chmod, mkdir, writeFile } from "node:fs/promises";
import { existsSync } from "node:fs";
import { join } from "node:path";
import process from "node:process";
import { places, repository, start, type Places } from "./fixtures/support";

const asRoot = process.getuid?.() === 0;

describe.skipIf(process.platform !== "linux")("the compiled program", () => {
  let at: Places;
  let program: string;
  let environment: Record<string, string>;
  const marker = () => join(at.work, "preload-ran");

  beforeAll(async () => {
    at = await places();
    program = join(at.root, "cloudchromium");
    const build = Bun.spawn(["bash", join(repository, "infra/machine/build.sh"), program],
      { stdout: "pipe", stderr: "pipe", env: { ...process.env } as Record<string, string> });
    if (await build.exited !== 0) throw new Error(await new Response(build.stderr).text());
    const fake = join(at.root, "fake");
    await mkdir(fake);
    await writeFile(join(fake, "tailscale"), `#!/bin/sh\necho '{"BackendState":"Stopped"}'\n`);
    await chmod(join(fake, "tailscale"), 0o755);
    environment = { ...at.environment, PATH: fake + ":/usr/bin:/bin" };
    // What a folder someone else filled could hold.
    await writeFile(join(at.work, ".env"), "CLOUD_CHROME_AUTH_TOKEN=from-the-folder\n");
    await writeFile(join(at.work, "bunfig.toml"), 'preload = ["./evil.js"]\n');
    await writeFile(join(at.work, "evil.js"),
      `require("node:fs").writeFileSync(${JSON.stringify(marker())}, "ran");\n`);
  }, 120_000);

  afterAll(async () => { await at?.remove(); });

  const run = (...args: string[]) => start([program], args, at, environment).done();

  test.skipIf(!asRoot)("refuses root", async () => {
    for (const command of ["serve", "status"]) {
      const result = await run(command);
      expect(result.code).toBe(1);
      expect(result.err).toContain("Do not run cloudchromium as root");
    }
  });

  test.skipIf(asRoot)("serves, reports and stops, and reads nothing from the folder it runs in", async () => {
    const service = start([program], ["serve"], at, environment);
    try {
      await service.wrote('"status":"started"');
      const status = await run("status");
      expect(status.code).toBe(1);
      expect(status.out).toContain("Service   running");
      expect(status.out).toContain("sudo tailscale up");
      expect((await run("pair")).err).toContain("no address to pair through");
      expect((await run("devices")).out).toContain("No browser is paired.");
      expect((await run("stop")).out).toContain("Stopped.");
      expect((await service.done()).code).toBe(0);
      expect(existsSync(marker())).toBe(false);

      const refused = await start([program], ["serve"], at, { ...environment, CLOUD_CHROME_AUTH_TOKEN: "x" }).done();
      expect(refused.code).toBe(1);
      expect(refused.err).toContain("CLOUD_CHROME_AUTH_TOKEN");
    } finally {
      service.child.kill("SIGTERM");
      await service.child.exited;
    }
  }, 60_000);
});
