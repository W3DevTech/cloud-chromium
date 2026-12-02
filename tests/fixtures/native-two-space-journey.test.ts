import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { describe, it } from "bun:test";
import { assertSecretRotated } from "./native-two-space-journey";
import { serveNativeViewerFixture } from "./native-viewer-server";

describe("native two-Space secret assertions", () => {
  it("keeps secret values out of the assertion message", () => {
    const secretCanary = "PRIVATE-SESSION-CANARY-DO-NOT-LOG";
    assert.throws(
      () => assertSecretRotated(secretCanary, secretCanary, "session rotation failed"),
      error => {
        assert(error instanceof Error);
        assert.match(error.message, /session rotation failed/);
        assert.equal(error.message.includes(secretCanary), false);
        return true;
      },
    );
  });

  it("holds a real top-level fixture navigation until the test releases it", async () => {
    const fixture = serveNativeViewerFixture(0);
    const id = randomUUID();
    const route = new URL(`/s2-concurrent/${id}/`, fixture.url);
    let responseReceived = false;
    let released = false;
    const navigation = fetch(new URL("page", route)).then(response => {
      responseReceived = true;
      return response;
    });
    try {
      const deadline = Date.now() + 2_000;
      let waiting = false;
      while (!waiting && Date.now() < deadline) {
        const status = await fetch(new URL("status", route));
        assert.equal(status.status, 200);
        waiting = (await status.json() as { waiting?: boolean }).waiting === true;
        if (!waiting) await Bun.sleep(10);
      }
      assert.equal(waiting, true, "Fixture did not observe the held top-level navigation");
      assert.equal(responseReceived, false, "Held navigation returned before fixture release");
      const release = await fetch(new URL("release", route), { method: "POST" });
      assert.equal(release.status, 204);
      released = true;
      const page = await navigation;
      assert.equal(page.status, 200);
      assert.match(await page.text(), /Concurrent B navigation/);
      const status = await fetch(new URL("status", route));
      assert.equal((await status.json() as { waiting?: boolean }).waiting, false);
    } finally {
      if (!released) await fetch(new URL("release", route), { method: "POST" });
      await fixture.stop(true);
    }
  });
});
