import { describe, expect, test } from "bun:test";
import { FileGrantService } from "../src";

describe("control-plane opaque file grants", () => {
  test("authorizes a grant only for its Space, principal, direction, and lifetime", () => {
    const grants = new FileGrantService();
    const upload = grants.issue({
      grantId: "upload-a",
      spaceId: "space-a",
      principalId: "owner-a",
      direction: "upload",
      nowMs: 1_000,
      ttlMs: 100
    });

    expect(grants.assertAuthorized({
      grantId: upload.grantId,
      spaceId: "space-a",
      principalId: "owner-a",
      direction: "upload",
      nowMs: 1_050
    })).toEqual(upload);

    expect(() => grants.assertAuthorized({
      grantId: upload.grantId,
      spaceId: "space-b",
      principalId: "owner-a",
      direction: "upload",
      nowMs: 1_050
    })).toThrow("File grant is not authorized");
    expect(() => grants.assertAuthorized({
      grantId: upload.grantId,
      spaceId: "space-a",
      principalId: "owner-a",
      direction: "download",
      nowMs: 1_050
    })).toThrow("File grant is not authorized");
    expect(() => grants.assertAuthorized({
      grantId: upload.grantId,
      spaceId: "space-a",
      principalId: "owner-a",
      direction: "upload",
      nowMs: 1_100
    })).toThrow("File grant is not authorized");
  });

  test("revocation prevents reuse without retaining a local path", () => {
    const grants = new FileGrantService();
    const download = grants.issue({
      spaceId: "space-a",
      principalId: "owner-a",
      direction: "download",
      nowMs: 1_000,
      ttlMs: 1_000
    });

    expect(download.grantId).toMatch(/^file-grant-/);
    expect(download).not.toHaveProperty("path");
    expect(grants.revoke(download.grantId)).toBe(true);
    expect(grants.get(download.grantId)).toBeUndefined();
    expect(grants.revoke(download.grantId)).toBe(false);
  });
});
