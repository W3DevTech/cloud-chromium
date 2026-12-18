import { describe, expect, test } from "bun:test";
import { BoatApiError, BoatHttpClient } from "../src/boat";

interface Call { method: string; url: string; headers: Record<string, string> }

function client(respond: (call: Call) => Response): { boat: BoatHttpClient; calls: Call[] } {
  const calls: Call[] = [];
  const fetchImpl = (async (url: string, init: RequestInit) => {
    const call = { method: String(init.method), url: String(url), headers: { ...(init.headers as Record<string, string>) } };
    calls.push(call);
    return respond(call);
  }) as unknown as typeof fetch;
  return { boat: new BoatHttpClient({ apiKey: "k", baseUrl: "https://boat.test/api/v1", fetch: fetchImpl }), calls };
}

const ID = "bx_abc123def";
const needsConfirm = (call: Call): Response =>
  call.headers["x-ascii-confirm-delete"] === ID
    ? new Response(null, { status: 202 })
    : Response.json({ error: "delete_confirmation_required" }, { status: 409 });

describe("BoatHttpClient.delete", () => {
  test("confirms the exact sandbox id so boat accepts the delete", async () => {
    const { boat, calls } = client(needsConfirm);
    await boat.delete(ID);
    expect(calls).toHaveLength(1);
    expect(calls[0]!.method).toBe("DELETE");
    expect(calls[0]!.url).toBe("https://boat.test/api/v1/sandboxes/" + ID);
    expect(calls[0]!.headers["x-ascii-confirm-delete"]).toBe(ID);
  });

  test("treats 404 as already deleted", async () => {
    const { boat } = client(() => Response.json({ error: "not_found" }, { status: 404 }));
    await boat.delete(ID);
  });

  test("still throws on 409 and other errors", async () => {
    const conflict = client(() => Response.json({ error: "delete_confirmation_required" }, { status: 409 }));
    const error = await conflict.boat.delete(ID).catch((e: unknown) => e);
    expect(error).toBeInstanceOf(BoatApiError);
    expect((error as BoatApiError).status).toBe(409);
    const broken = client(() => Response.json({ error: "boom" }, { status: 500 }));
    await expect(broken.boat.delete(ID)).rejects.toBeInstanceOf(BoatApiError);
  });
});
