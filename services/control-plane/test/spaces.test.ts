import { describe, expect, test } from "bun:test";
import { SpaceRegistry } from "../src";

describe("control-plane Space registry", () => {
  test("creates isolated Spaces and filters deletion-requested records", () => {
    const spaces = new SpaceRegistry();
    const first = spaces.create({
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "local"
    });
    const second = spaces.create({
      teamId: "team-b",
      ownerId: "owner-b",
      profileRef: "profile-b",
      location: "cloud"
    });

    expect(first.id).toBe("space-1");
    expect(second.id).toBe("space-2");
    expect(first.profileRef).not.toBe(second.profileRef);
    expect(spaces.list("team-a").map((space) => space.id)).toEqual([first.id]);

    spaces.requestDelete(first.id, first.ownerId, 2_000);
    expect(spaces.get(first.id)?.deletionState).toBe("deletion_requested");
    expect(spaces.list("team-a")).toEqual([]);
    expect(spaces.get(second.id)?.deletionState).toBe("active");
  });

  test("requires owner authorization and explicit deletion request", () => {
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "local"
    });

    expect(() => spaces.requestDelete(space.id, "member-a", 2_000)).toThrow();
    expect(() => spaces.finalizeDelete(space.id)).toThrow();

    spaces.requestDelete(space.id, "owner-a", 2_000);
    const deleted = spaces.finalizeDelete(space.id);
    expect(deleted.id).toBe(space.id);
    expect(spaces.get(space.id)).toBeUndefined();
  });
});
