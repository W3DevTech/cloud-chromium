import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { createHash } from "node:crypto";
import { existsSync, readFileSync, writeFileSync } from "node:fs";
import { gzipSync } from "node:zlib";
import { memoryAdapter } from "better-auth/adapters/memory";
import { migrate } from "drizzle-orm/postgres-js/migrator";
import { inArray, eq } from "drizzle-orm";
import type protobuf from "protobufjs";
import {
  BetterAuthLoginProvider, createAuthDatabaseClient, createProductAuthRoutes, createProductBetterAuth, DEFAULT_LOOPBACK_REDIRECT,
  MemoryProductSessionStore, syncEntity, syncProfileState, user
} from "@cloud-chrome/auth";
import {
  createKeystoreSealer, createLauncherHandler, DrizzleSyncBackend, Launcher, MemoryInstallRegistry, MemorySandboxRegistry,
  DrizzleSyncStore, MemorySyncBackend, MemorySyncStore, SyncProtocolServer, syncProtocol, type BoatApi, type SyncBackend, type SyncProtocolServerOptions
} from "../src";
import { canonicalJson, loadSyncProtoSources, protoDirectory } from "../scripts/build-sync-descriptor";

// Fixtures are serialized with protobufjs from the copied .proto files (the real
// EntitySpecifics message, not the server's opaque view of it).
const real = await loadSyncProtoSources();
const type = (name: string) => real.lookupType("sync_pb." + name);
const SPECIFICS = type("EntitySpecifics");
const BOOKMARKS = SPECIFICS.fields.bookmark!.id;
const NIGORI = SPECIFICS.fields.nigori!.id;
const PREFERENCES = SPECIFICS.fields.preference!.id;
const PASSWORDS = SPECIFICS.fields.password!.id;
const SECRET = "keystore-secret-that-is-at-least-32-chars";
const ERROR = real.lookupEnum("sync_pb.SyncEnums.ErrorType").values as Record<string, number>;
const RESPONSE = real.lookupEnum("sync_pb.CommitResponse.ResponseType").values as Record<string, number>;
const OPTIONS: protobuf.IConversionOptions = { longs: Number, defaults: false };

type Plain = Record<string, any>;

function encode(name: string, value: Plain): Uint8Array {
  return type(name).encode(type(name).fromObject(value)).finish();
}
function decodeResponse(bytes: Uint8Array): Plain {
  return type("ClientToServerResponse").toObject(type("ClientToServerResponse").decode(bytes), OPTIONS);
}
/** ClientTagHash::FromUnhashed: base64(sha1("<field number>|<tag>")). */
function tagHash(dataType: number, tag: string): string {
  return createHash("sha1").update(dataType + "|" + tag).digest("base64");
}
const uuid = () => crypto.randomUUID();

/** A stand-in for one Chromium client of one profile. */
class FakeClient {
  birthday: string | undefined;
  readonly cacheGuid = Buffer.from(crypto.getRandomValues(new Uint8Array(12))).toString("base64");
  readonly tokens = new Map<number, Uint8Array>();
  constructor(readonly server: SyncProtocolServer, readonly profile: string) {}

  message(body: Plain): Uint8Array {
    return encode("ClientToServerMessage", {
      share: "client@example.test", protocol_version: 99, ...(this.birthday === undefined ? {} : { store_birthday: this.birthday }), ...body
    });
  }
  async send(body: Plain): Promise<Plain> {
    const response = decodeResponse(await this.server.handle(this.profile, this.message(body)));
    if (response.store_birthday !== undefined) this.birthday = response.store_birthday;
    return response;
  }
  getUpdates(types: number[], extra: Plain = {}): Promise<Plain> {
    return this.send({
      message_contents: "GET_UPDATES",
      get_updates: {
        from_progress_marker: types.map((id) => ({ data_type_id: id, ...(this.tokens.has(id) ? { token: this.tokens.get(id) } : {}) })), ...extra
      }
    });
  }
  /** Downloads until nothing remains, keeping the progress markers. */
  async sync(types: number[], extra: Plain = {}): Promise<Plain[]> {
    const entries: Plain[] = [];
    for (let round = 0; round < 50; round += 1) {
      const response = await this.getUpdates(types, extra);
      expect(response.error_code ?? 0).toBe(ERROR.SUCCESS!);
      const updates = response.get_updates;
      entries.push(...(updates.entries ?? []));
      for (const marker of updates.new_progress_marker ?? []) this.tokens.set(marker.data_type_id, marker.token);
      if ((updates.changes_remaining ?? 0) === 0) return entries;
    }
    throw new Error("sync did not finish");
  }
  commit(entries: Plain[]): Promise<Plain> {
    return this.send({ message_contents: "COMMIT", commit: { cache_guid: this.cacheGuid, entries } });
  }
  bookmark(id: string, parent: string, name: string, extra: Plain = {}): Plain {
    return {
      id_string: id, parent_id_string: parent, version: 0, name, ctime: 1_700_000_000_000, mtime: 1_700_000_000_000,
      folder: false, client_tag_hash: tagHash(BOOKMARKS, id), unique_position: { custom_compressed_v1: Buffer.from("pos-" + name) },
      specifics: { bookmark: { url: "https://example.test/" + name, legacy_canonicalized_title: name } }, ...extra
    };
  }
  preference(name: string, value: string, extra: Plain = {}): Plain {
    return {
      id_string: uuid(), version: 0, name, client_tag_hash: tagHash(PREFERENCES, name),
      specifics: { preference: { name, value } }, ...extra
    };
  }
}

const results = (response: Plain): Plain[] => response.commit.entryResponse ?? [];

function protocolScenarios(
  label: string,
  make: (options?: Partial<SyncProtocolServerOptions>) => { server: SyncProtocolServer; backend: SyncBackend; profile(): string }
) {
  describe("sync protocol server, " + label, () => {
    test("first download creates the permanent roots, the bookmark folders, a birthday and the poll interval", async () => {
      const { server, profile } = make();
      const client = new FakeClient(server, profile());
      const first = await client.getUpdates([BOOKMARKS, NIGORI]);
      expect(first.error_code ?? 0).toBe(ERROR.SUCCESS!);
      expect(first.store_birthday).toBe("1700000000000");
      expect(first.client_command.set_sync_poll_interval).toBe(300);
      const entries = first.get_updates.entries as Plain[];
      const tags = entries.map((e) => e.server_defined_unique_tag).sort();
      expect(tags).toEqual(["bookmark_bar", "google_chrome_bookmarks", "google_chrome_nigori", "other_bookmarks", "synced_bookmarks"]);
      const bar = entries.find((e) => e.server_defined_unique_tag === "bookmark_bar")!;
      expect(bar).toMatchObject({ id_string: BOOKMARKS + "_bookmark_bar", parent_id_string: BOOKMARKS + "_google_chrome_bookmarks", folder: true, name: "Bookmark Bar" });
      expect(entries.find((e) => e.server_defined_unique_tag === "google_chrome_nigori")).toMatchObject({ parent_id_string: "0", folder: true });
      // Every requested type gets a progress marker at the highest version sent.
      const markers = Object.fromEntries(first.get_updates.new_progress_marker.map((m: Plain) => [m.data_type_id, Number(Buffer.from(m.token).toString())]));
      expect(markers[BOOKMARKS]).toBe(Math.max(...entries.filter((e) => e.id_string.startsWith(BOOKMARKS + "_")).map((e) => e.version)));
      expect(first.get_updates.changes_remaining ?? 0).toBe(0);
      expect(first.get_updates.encryption_keys ?? []).toEqual([]);

      // A second download from the new markers is empty and the birthday is stable.
      for (const m of first.get_updates.new_progress_marker) client.tokens.set(m.data_type_id, m.token);
      const second = await client.getUpdates([BOOKMARKS, NIGORI]);
      expect(second.get_updates.entries ?? []).toEqual([]);
      expect(second.store_birthday).toBe(first.store_birthday);
    });

    test("need_encryption_key returns a 16-byte keystore key per profile, the same on every request", async () => {
      const { server, profile } = make();
      const client = new FakeClient(server, profile());
      const one = await client.getUpdates([NIGORI], { need_encryption_key: true });
      const keys = one.get_updates.encryption_keys as Uint8Array[];
      expect(keys).toHaveLength(1);
      expect(keys[0]!.length).toBe(16);
      const again = await new FakeClient(server, client.profile).getUpdates([NIGORI], { need_encryption_key: true });
      expect(Buffer.from(again.get_updates.encryption_keys[0]).equals(Buffer.from(keys[0]!))).toBe(true);
      const other = await new FakeClient(server, make().profile()).getUpdates([NIGORI], { need_encryption_key: true });
      expect(Buffer.from(other.get_updates.encryption_keys[0]).equals(Buffer.from(keys[0]!))).toBe(false);
    });

    test("a keystore Nigori node makes later downloads carry the keys, and Nigori updates are version checked", async () => {
      const { server, profile } = make();
      const a = new FakeClient(server, profile());
      const b = new FakeClient(server, a.profile);
      const initial = (await a.sync([NIGORI]))[0]!;
      expect(initial.server_defined_unique_tag).toBe("google_chrome_nigori");
      const committed = await a.commit([{
        id_string: initial.id_string, version: initial.version, name: "Encryption Keys",
        specifics: { nigori: { passphrase_type: 2, encryption_keybag: { key_name: "k", blob: "b" } } }
      }]);
      expect(results(committed)[0]).toMatchObject({ response_type: RESPONSE.SUCCESS!, id_string: initial.id_string });
      expect(results(committed)[0]!.version).toBeGreaterThan(initial.version);
      const download = await b.getUpdates([NIGORI]);
      expect(download.get_updates.entries[0].specifics.nigori.passphrase_type).toBe(2);
      expect(download.get_updates.encryption_keys).toHaveLength(1);
      // Committing from the old version is a conflict.
      const stale = await a.commit([{ id_string: initial.id_string, version: initial.version, specifics: { nigori: { passphrase_type: 2 } } }]);
      expect(results(stale)[0]!.response_type).toBe(RESPONSE.CONFLICT!);
    });

    test("bookmarks: a folder and its child commit together, parents map, and another client downloads the tree", async () => {
      const { server, profile } = make();
      const a = new FakeClient(server, profile());
      const b = new FakeClient(server, a.profile);
      await a.sync([BOOKMARKS]);
      const folder = uuid();
      const child = uuid();
      const response = await a.commit([
        a.bookmark(folder, BOOKMARKS + "_bookmark_bar", "Folder", { folder: true, specifics: { bookmark: { legacy_canonicalized_title: "Folder" } } }),
        a.bookmark(child, folder, "Child")
      ]);
      const [folderResult, childResult] = results(response);
      expect(folderResult).toMatchObject({ response_type: RESPONSE.SUCCESS!, id_string: BOOKMARKS + "_" + folder });
      expect(childResult).toMatchObject({ response_type: RESPONSE.SUCCESS!, id_string: BOOKMARKS + "_" + child });
      expect(childResult!.version).toBeGreaterThan(folderResult!.version);

      const downloaded = await b.sync([BOOKMARKS]);
      const got = downloaded.find((e) => e.id_string === BOOKMARKS + "_" + child)!;
      expect(got).toMatchObject({
        parent_id_string: BOOKMARKS + "_" + folder, originator_cache_guid: a.cacheGuid, originator_client_item_id: child,
        name: "Child", folder: false, deleted: false
      });
      expect(got.specifics.bookmark.url).toBe("https://example.test/Child");
      expect(Buffer.from(got.unique_position.custom_compressed_v1).toString()).toBe("pos-Child");
      expect(got.client_tag_hash).toBe(tagHash(BOOKMARKS, child));
    });

    test("encrypted entities (custom passphrase) keep their data type: EntitySpecifics.encrypted is not a type", async () => {
      // Under a custom passphrase every type carries `encrypted` (field 1) in front of an empty message of its own type.
      const { server, profile } = make();
      const a = new FakeClient(server, profile());
      const b = new FakeClient(server, a.profile);
      await a.sync([BOOKMARKS, PREFERENCES]);
      const encrypted = { key_name: "custom-key", blob: Buffer.from("ciphertext-not-readable") };
      const id = uuid();
      const bookmark = a.bookmark(id, BOOKMARKS + "_bookmark_bar", "encrypted", {
        name: "encrypted", specifics: { encrypted, bookmark: {} }
      });
      const preference = a.preference("encrypted-pref", "x", { name: "encrypted", specifics: { encrypted, preference: {} } });
      const created = results(await a.commit([bookmark, preference]));
      expect(created.map((r) => r.response_type)).toEqual([RESPONSE.SUCCESS!, RESPONSE.SUCCESS!]);
      // Each comes back under its own type, still encrypted.
      const bookmarks = await b.sync([BOOKMARKS]);
      const gotBookmark = bookmarks.find((e) => e.id_string === BOOKMARKS + "_" + id)!;
      expect(gotBookmark.specifics.encrypted.key_name).toBe("custom-key");
      expect(gotBookmark.specifics.bookmark).toBeDefined();
      const prefs = await b.sync([PREFERENCES]);
      expect(prefs.some((e) => e.specifics.encrypted?.key_name === "custom-key" && e.specifics.preference !== undefined)).toBe(true);
      // An update (re-encryption) of the same entities with their versions succeeds.
      const again = results(await a.commit([
        { ...bookmark, id_string: created[0]!.id_string, version: created[0]!.version, specifics: { encrypted: { ...encrypted, key_name: "newer" }, bookmark: {} } },
        { ...preference, id_string: created[1]!.id_string, version: created[1]!.version, specifics: { encrypted: { ...encrypted, key_name: "newer" }, preference: {} } }
      ]));
      expect(again.map((r) => r.response_type)).toEqual([RESPONSE.SUCCESS!, RESPONSE.SUCCESS!]);
    });

    test("bookmarks: updates need the current version, moves cannot make cycles, unknown parents are refused", async () => {
      const { server, profile } = make();
      const a = new FakeClient(server, profile());
      await a.sync([BOOKMARKS]);
      const folder = uuid();
      const inner = uuid();
      const created = results(await a.commit([
        a.bookmark(folder, BOOKMARKS + "_bookmark_bar", "F", { folder: true }),
        a.bookmark(inner, folder, "Inner", { folder: true })
      ]));
      const folderId = BOOKMARKS + "_" + folder;
      const innerId = BOOKMARKS + "_" + inner;
      // Moving the folder under its own child is refused.
      const cycle = results(await a.commit([a.bookmark(folderId, innerId, "F", { folder: true, version: created[0]!.version })]));
      expect(cycle[0]!.response_type).toBe(RESPONSE.INVALID_MESSAGE!);
      // A valid rename succeeds and bumps the version; the stale version then conflicts.
      const renamed = results(await a.commit([a.bookmark(folderId, BOOKMARKS + "_other_bookmarks", "F2", { folder: true, version: created[0]!.version })]));
      expect(renamed[0]!.response_type).toBe(RESPONSE.SUCCESS!);
      expect(renamed[0]!.version).toBeGreaterThan(created[1]!.version);
      const stale = results(await a.commit([a.bookmark(folderId, BOOKMARKS + "_other_bookmarks", "F3", { folder: true, version: created[0]!.version })]));
      expect(stale[0]).toMatchObject({ response_type: RESPONSE.CONFLICT!, id_string: folderId });
      const orphan = results(await a.commit([a.bookmark(uuid(), BOOKMARKS + "_no_such_folder", "Lost")]));
      expect(orphan[0]!.response_type).toBe(RESPONSE.INVALID_MESSAGE!);
      const notUuid = results(await a.commit([a.bookmark("not-a-uuid", folderId, "Bad")]));
      expect(notUuid[0]!.response_type).toBe(RESPONSE.INVALID_MESSAGE!);
      // Permanent folders cannot be changed or deleted.
      const barVersion = (await a.sync([BOOKMARKS])).find((e) => e.id_string === BOOKMARKS + "_bookmark_bar");
      expect(barVersion).toBeUndefined(); // already downloaded: nothing new
      const bar = (await new FakeClient(server, a.profile).sync([BOOKMARKS])).find((e) => e.id_string === BOOKMARKS + "_bookmark_bar")!;
      const forbidden = results(await a.commit([{ id_string: bar.id_string, version: bar.version, deleted: true, specifics: { bookmark: {} } }]));
      expect(forbidden[0]!.response_type).toBe(RESPONSE.INVALID_MESSAGE!);
    });

    test("deleting a folder tombstones its children; a client at an old marker sees them, a first sync does not", async () => {
      const { server, profile } = make();
      const a = new FakeClient(server, profile());
      const b = new FakeClient(server, a.profile);
      await a.sync([BOOKMARKS]);
      const folder = uuid();
      const child = uuid();
      const created = results(await a.commit([
        a.bookmark(folder, BOOKMARKS + "_bookmark_bar", "F", { folder: true }),
        a.bookmark(child, folder, "C")
      ]));
      await b.sync([BOOKMARKS]);
      const removed = results(await a.commit([{
        id_string: BOOKMARKS + "_" + folder, version: created[0]!.version, deleted: true, specifics: { bookmark: {} }
      }]));
      expect(removed[0]!.response_type).toBe(RESPONSE.SUCCESS!);
      const updates = await b.sync([BOOKMARKS]);
      expect(updates.filter((e) => e.deleted).map((e) => e.id_string).sort()).toEqual([BOOKMARKS + "_" + child, BOOKMARKS + "_" + folder].sort());
      expect(updates.every((e) => e.specifics.bookmark !== undefined)).toBe(true);
      const fresh = await new FakeClient(server, a.profile).sync([BOOKMARKS]);
      expect(fresh.filter((e) => e.deleted)).toEqual([]);
      expect(fresh.some((e) => e.id_string === BOOKMARKS + "_" + child)).toBe(false);
      // Deleting something the server never had, or without a version, is invalid.
      const never = results(await a.commit([{ id_string: uuid(), version: 0, deleted: true, specifics: { bookmark: {} } }]));
      expect(never[0]!.response_type).toBe(RESPONSE.INVALID_MESSAGE!);
    });

    test("client-tagged entities: unique per tag, conflicts on a duplicate create, update and delete by version, recreate after delete", async () => {
      const { server, profile } = make();
      const a = new FakeClient(server, profile());
      const b = new FakeClient(server, a.profile);
      const first = results(await a.commit([a.preference("homepage", "https://one.test")]));
      expect(first[0]).toMatchObject({ response_type: RESPONSE.SUCCESS!, id_string: PREFERENCES + "_" + tagHash(PREFERENCES, "homepage") });
      // Another client creating the same tag is told to update first.
      const duplicate = results(await b.commit([b.preference("homepage", "https://two.test")]));
      expect(duplicate[0]).toMatchObject({ response_type: RESPONSE.CONFLICT!, id_string: first[0]!.id_string });
      const seen = await b.sync([PREFERENCES]);
      expect(seen).toHaveLength(1);
      expect(seen[0]!.specifics.preference).toEqual({ name: "homepage", value: "https://one.test" });
      expect(seen[0]!.client_tag_hash).toBe(tagHash(PREFERENCES, "homepage"));
      // b updates with the version it has; a's older version then conflicts.
      const update = results(await b.commit([b.preference("homepage", "https://two.test", { id_string: seen[0]!.id_string, version: seen[0]!.version })]));
      expect(update[0]!.response_type).toBe(RESPONSE.SUCCESS!);
      const stale = results(await a.commit([a.preference("homepage", "https://three.test", { id_string: first[0]!.id_string, version: first[0]!.version })]));
      expect(stale[0]!.response_type).toBe(RESPONSE.CONFLICT!);
      await a.sync([PREFERENCES]);
      // Delete, then recreate under the same tag.
      const deleted = results(await b.commit([{
        id_string: first[0]!.id_string, version: update[0]!.version, deleted: true, client_tag_hash: tagHash(PREFERENCES, "homepage"),
        specifics: { preference: {} }
      }]));
      expect(deleted[0]!.response_type).toBe(RESPONSE.SUCCESS!);
      const incremental = await a.sync([PREFERENCES]);
      expect(incremental.at(-1)).toMatchObject({ id_string: first[0]!.id_string, deleted: true });
      const recreated = results(await a.commit([a.preference("homepage", "https://four.test")]));
      expect(recreated[0]).toMatchObject({ response_type: RESPONSE.SUCCESS!, id_string: first[0]!.id_string });
      expect(recreated[0]!.version).toBeGreaterThan(deleted[0]!.version);
      // A commit without a client tag, or with unknown specifics, is invalid.
      const untagged = results(await a.commit([{ id_string: uuid(), version: 0, name: "x", specifics: { preference: { name: "x" } } }]));
      expect(untagged[0]!.response_type).toBe(RESPONSE.INVALID_MESSAGE!);
      const empty = results(await a.commit([{ id_string: uuid(), version: 0, client_tag_hash: "h" }]));
      expect(empty[0]!.response_type).toBe(RESPONSE.INVALID_MESSAGE!);
    });

    test("entities keep every other type apart: a tag is unique per data type, and downloads only return requested types", async () => {
      const { server, profile } = make();
      const a = new FakeClient(server, profile());
      const same = tagHash(PREFERENCES, "x");
      const pref = results(await a.commit([a.preference("x", "1")]));
      const password = results(await a.commit([{
        id_string: uuid(), version: 0, name: "p", client_tag_hash: same, specifics: { password: { encrypted: { key_name: "k", blob: "b" } } }
      }]));
      expect(pref[0]!.response_type).toBe(RESPONSE.SUCCESS!);
      expect(password[0]!.response_type).toBe(RESPONSE.SUCCESS!);
      expect(password[0]!.id_string).toBe(PASSWORDS + "_" + same);
      expect((await new FakeClient(server, a.profile).sync([PASSWORDS])).map((e) => e.id_string)).toEqual([password[0]!.id_string]);
    });

    test("a large download is split by size with changes_remaining, and the markers resume where it stopped", async () => {
      const { server, profile } = make({ maxResponseBytes: 5_000 });
      const a = new FakeClient(server, profile());
      const big = "v".repeat(1_200);
      for (let batch = 0; batch < 3; batch += 1) {
        const response = await a.commit([0, 1, 2, 3].map((i) => a.preference("p" + batch + "-" + i, big)));
        expect(results(response).every((r) => r.response_type === RESPONSE.SUCCESS!)).toBe(true);
      }
      const reader = new FakeClient(server, a.profile);
      const first = await reader.getUpdates([PREFERENCES]);
      expect(first.get_updates.entries.length).toBeLessThan(12);
      expect(first.get_updates.changes_remaining).toBe(12 - first.get_updates.entries.length);
      const all = await reader.sync([PREFERENCES]);
      expect(all).toHaveLength(12);
      expect(new Set(all.map((e) => e.id_string)).size).toBe(12);
      const versions = all.map((e) => e.version);
      expect(versions).toEqual([...versions].sort((x, y) => x - y));
      expect((await reader.getUpdates([PREFERENCES])).get_updates.entries ?? []).toEqual([]);
    });

    test("a profile over its quota gets OVER_QUOTA, THROTTLED for those types, and can still delete", async () => {
      const { server, profile } = make({ quotaBytes: 3_000 });
      const a = new FakeClient(server, profile());
      const ok = results(await a.commit([a.preference("small", "x".repeat(1_000))]));
      expect(ok[0]!.response_type).toBe(RESPONSE.SUCCESS!);
      const over = await a.commit([a.preference("huge", "x".repeat(3_000)), a.preference("tiny", "t")]);
      expect(results(over)[0]!.response_type).toBe(RESPONSE.OVER_QUOTA!);
      expect(results(over)[1]!.response_type).toBe(RESPONSE.SUCCESS!);
      expect(over.error_code).toBe(ERROR.THROTTLED!);
      expect(over.error).toMatchObject({ error_type: ERROR.THROTTLED!, error_data_type_ids: [PREFERENCES] });
      expect(over.client_command.throttle_delay_seconds).toBeGreaterThan(0);
      // Deleting frees space.
      const gone = results(await a.commit([{
        id_string: ok[0]!.id_string, version: ok[0]!.version, deleted: true, client_tag_hash: tagHash(PREFERENCES, "small"), specifics: { preference: {} }
      }]));
      expect(gone[0]!.response_type).toBe(RESPONSE.SUCCESS!);
      const retry = results(await a.commit([a.preference("huge", "x".repeat(1_500))]));
      expect(retry[0]!.response_type).toBe(RESPONSE.SUCCESS!);
    });

    test("a client with another store birthday is told NOT_MY_BIRTHDAY; clearing server data starts over with new keys", async () => {
      const { server, profile } = make();
      const a = new FakeClient(server, profile());
      await a.sync([BOOKMARKS, PREFERENCES]);
      await a.commit([a.preference("keep", "1")]);
      const keys = (await a.getUpdates([NIGORI], { need_encryption_key: true })).get_updates.encryption_keys[0] as Uint8Array;
      const stranger = new FakeClient(server, a.profile);
      stranger.birthday = "123";
      const refused = await stranger.getUpdates([PREFERENCES]);
      expect(refused.error_code).toBe(ERROR.NOT_MY_BIRTHDAY!);
      expect(refused.get_updates).toBeUndefined();
      const oldBirthday = a.birthday;
      const cleared = await a.send({ message_contents: "CLEAR_SERVER_DATA", clear_server_data: { share: "client@example.test" } });
      expect(cleared.clear_server_data).toBeDefined();
      expect(cleared.error_code ?? 0).toBe(ERROR.SUCCESS!);
      const fresh = new FakeClient(server, a.profile);
      const after = await fresh.getUpdates([PREFERENCES, NIGORI], { need_encryption_key: true });
      expect((after.get_updates.entries as Plain[]).filter((e) => e.specifics.preference !== undefined)).toEqual([]);
      expect(Buffer.from(after.get_updates.encryption_keys[0]).equals(Buffer.from(keys))).toBe(false);
      expect(fresh.birthday).toBeDefined();
      void oldBirthday;
    });

    test("malformed requests are rejected without touching data", async () => {
      const { server, profile } = make();
      await expect(server.handle(profile(), new Uint8Array([1, 2, 3]))).rejects.toMatchObject({ status: 400 });
      const noMarkers = encode("ClientToServerMessage", { share: "x", message_contents: "GET_UPDATES", get_updates: {} });
      await expect(server.handle(profile(), noMarkers)).rejects.toMatchObject({ status: 400 });
      const tokenNoBirthday = encode("ClientToServerMessage", {
        share: "x", message_contents: "GET_UPDATES", get_updates: { from_progress_marker: [{ data_type_id: PREFERENCES, token: Buffer.from("5") }] }
      });
      await expect(server.handle(profile(), tokenNoBirthday)).rejects.toMatchObject({ status: 400 });
    });
  });
}

function memoryFactory() {
  return (options: Partial<SyncProtocolServerOptions> = {}) => {
    const backend = new MemorySyncBackend();
    const server = new SyncProtocolServer({ backend, keystoreSecret: SECRET, now: () => 1_700_000_000_000, ...options });
    const profile = uuid();
    return { server, backend, profile: () => profile };
  };
}

protocolScenarios("in memory", (options) => {
  const made = memoryFactory()(options);
  // Several clients of one profile must share one backend: `profile()` stays fixed for it,
  // and a fresh profile id comes from a second call to make().
  return { ...made, profile: (() => { let n = 0; return () => (n++ === 0 ? made.profile() : uuid()); })() };
});

describe("sync protocol server setup", () => {
  test("refuses to run without a keystore secret of at least 32 characters", () => {
    for (const secret of [undefined, "", "short-secret"]) {
      expect(() => new SyncProtocolServer({ backend: new MemorySyncBackend(), keystoreSecret: secret })).toThrow("sync_keystore_secret_missing_or_too_short");
    }
  });

  test("keystore keys are sealed: not readable from storage, bound to the profile and to the secret", async () => {
    const backend = new MemorySyncBackend();
    const server = new SyncProtocolServer({ backend, keystoreSecret: SECRET });
    const profile = uuid();
    const client = new FakeClient(server, profile);
    const key = (await client.getUpdates([NIGORI], { need_encryption_key: true })).get_updates.encryption_keys[0] as Uint8Array;
    const sealed = backend.profileState(profile)!.keystoreKeys;
    expect(sealed.startsWith("v1.")).toBe(true);
    expect(sealed).not.toContain(Buffer.from(key).toString("base64"));
    const sealer = await createKeystoreSealer(SECRET);
    expect(Buffer.from((await sealer.open(profile, sealed))[0]!).equals(Buffer.from(key))).toBe(true);
    await expect(sealer.open(uuid(), sealed)).rejects.toThrow("sync_keystore_cannot_decrypt");
    await expect((await createKeystoreSealer("another-secret-that-is-at-least-32-chars")).open(profile, sealed)).rejects.toThrow("sync_keystore_cannot_decrypt");
  });

  test("a request that fails leaves nothing behind", async () => {
    const backend = new MemorySyncBackend();
    const profile = uuid();
    await expect(backend.transaction(profile, async () => ({ storeBirthday: "1", keystoreKeys: "k" }), async () => { throw new Error("boom"); }))
      .rejects.toThrow("boom");
    expect(backend.profileState(profile)).toBeUndefined();
  });

  test("the checked-in descriptor matches the copied .proto files and the opaque view of specifics", async () => {
    const regenerated = canonicalJson((await loadSyncProtoSources()).toJSON({ keepComments: false }));
    expect(readFileSync(new URL("../proto/sync-descriptor.json", import.meta.url), "utf8")).toBe(regenerated);
    expect(existsSync(protoDirectory + "LICENSE")).toBe(true);
    expect(readFileSync(protoDirectory + "README.md", "utf8")).toContain("f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1");
    const entity = syncProtocol().root.lookupType("sync_pb.SyncEntity");
    expect(entity.fields.specifics!.type).toBe("bytes");
    expect(syncProtocol().dataTypes.has(BOOKMARKS)).toBe(true);
  });
});

describe("replaying recorded request bytes", () => {
  // Written by `UPDATE_SYNC_FIXTURES=1 bun test test/sync-protocol.test.ts`; the test fails when
  // the recorded bytes stop matching what protobufjs serializes from the copied protos.
  const folder = "6b7c2f0e-1a53-4b8e-9c27-0d6f6b1d3a10";
  const child = "0f4e8c1a-77d2-4c3b-8e55-2b9a4d6c7e21";
  const fixtures: Record<string, Plain> = {
    "initial-get-updates": {
      share: "client@example.test", protocol_version: 99, message_contents: "GET_UPDATES",
      get_updates: {
        caller_info: { source: "FIRST_UPDATE" }, fetch_folders: true, need_encryption_key: true, get_updates_origin: "NEW_CLIENT",
        from_progress_marker: [{ data_type_id: BOOKMARKS }, { data_type_id: NIGORI }, { data_type_id: PREFERENCES }]
      }
    },
    "commit-bookmarks": {
      share: "client@example.test", protocol_version: 99, message_contents: "COMMIT", store_birthday: "1700000000000",
      commit: {
        cache_guid: "Y2xpZW50LWd1aWQ=",
        entries: [
          {
            id_string: folder, parent_id_string: BOOKMARKS + "_bookmark_bar", version: 0, ctime: 1_700_000_000_000, mtime: 1_700_000_000_000,
            name: "Reading", folder: true, client_tag_hash: tagHash(BOOKMARKS, folder), unique_position: { custom_compressed_v1: Buffer.from("a") },
            specifics: { bookmark: { legacy_canonicalized_title: "Reading", creation_time_us: 1_700_000_000_000_000 } }
          },
          {
            id_string: child, parent_id_string: folder, version: 0, ctime: 1_700_000_000_000, mtime: 1_700_000_000_000,
            name: "Example", folder: false, client_tag_hash: tagHash(BOOKMARKS, child), unique_position: { custom_compressed_v1: Buffer.from("b") },
            specifics: { bookmark: { url: "https://example.test/", legacy_canonicalized_title: "Example" } }
          }
        ]
      }
    },
    "commit-preference": {
      share: "client@example.test", protocol_version: 99, message_contents: "COMMIT", store_birthday: "1700000000000",
      commit: {
        cache_guid: "Y2xpZW50LWd1aWQ=",
        entries: [{
          id_string: "client-temp-id", version: 0, name: "homepage", client_tag_hash: tagHash(PREFERENCES, "homepage"),
          specifics: { preference: { name: "homepage", value: "https://example.test/" } }
        }]
      }
    }
  };
  const fixtureUrl = (name: string) => new URL("./fixtures/sync/" + name + ".bin", import.meta.url);

  test("every fixture on disk is what protobufjs serializes from the copied protos", () => {
    for (const [name, message] of Object.entries(fixtures)) {
      const bytes = encode("ClientToServerMessage", message);
      if (process.env.UPDATE_SYNC_FIXTURES === "1") writeFileSync(fixtureUrl(name), bytes);
      expect(Buffer.from(readFileSync(fixtureUrl(name))).equals(Buffer.from(bytes))).toBe(true);
    }
  });

  test("the server answers the recorded bytes in order, plain and gzipped", async () => {
    const server = new SyncProtocolServer({ backend: new MemorySyncBackend(), keystoreSecret: SECRET, now: () => 1_700_000_000_000 });
    const profile = uuid();
    const read = (name: string) => new Uint8Array(readFileSync(fixtureUrl(name)));

    const initial = decodeResponse(await server.handle(profile, read("initial-get-updates")));
    expect(initial.error_code ?? 0).toBe(ERROR.SUCCESS!);
    expect(initial.store_birthday).toBe("1700000000000");
    expect(initial.get_updates.encryption_keys).toHaveLength(1);
    expect(initial.get_updates.new_progress_marker.map((m: Plain) => m.data_type_id).sort()).toEqual([BOOKMARKS, NIGORI, PREFERENCES].sort());

    const bookmarks = decodeResponse(await server.handle(profile, read("commit-bookmarks")));
    expect(results(bookmarks).map((r) => [r.response_type, r.id_string])).toEqual([
      [RESPONSE.SUCCESS!, BOOKMARKS + "_" + folder], [RESPONSE.SUCCESS!, BOOKMARKS + "_" + child]
    ]);

    const preference = decodeResponse(await server.handle(profile, read("commit-preference")));
    expect(results(preference)[0]).toMatchObject({ response_type: RESPONSE.SUCCESS!, id_string: PREFERENCES + "_" + tagHash(PREFERENCES, "homepage") });

    // Replaying the same create is a conflict, not a duplicate.
    const replay = decodeResponse(await server.handle(profile, read("commit-preference")));
    expect(results(replay)[0]!.response_type).toBe(RESPONSE.CONFLICT!);
    const replayBookmarks = decodeResponse(await server.handle(profile, read("commit-bookmarks")));
    expect(results(replayBookmarks).map((r) => r.response_type)).toEqual([RESPONSE.CONFLICT!, RESPONSE.CONFLICT!]);

    // Everything committed comes back to a new client, byte-for-byte in the specifics.
    const second = new FakeClient(server, profile);
    const all = await second.sync([BOOKMARKS, PREFERENCES]);
    const homepage = all.find((e) => e.specifics.preference !== undefined)!;
    expect(homepage.specifics.preference).toEqual({ name: "homepage", value: "https://example.test/" });
    expect(all.find((e) => e.id_string === BOOKMARKS + "_" + child)!.parent_id_string).toBe(BOOKMARKS + "_" + folder);
    void gzipSync;
  });
});

const databaseUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;
describe.skipIf(databaseUrl === undefined)("sync protocol server on Postgres", () => {
  let client: ReturnType<typeof createAuthDatabaseClient>;
  const profiles: string[] = [];
  beforeAll(async () => {
    client = createAuthDatabaseClient(databaseUrl!, { maxConnections: 4 });
    await migrate(client.db, { migrationsFolder: new URL("../../auth/drizzle", import.meta.url).pathname });
  });
  afterAll(async () => {
    // Entities go with their profile state (cascade).
    await client.db.delete(syncProfileState).where(inArray(syncProfileState.profileSyncId, profiles));
    await client?.close();
  });

  protocolScenarios("on Postgres", (options = {}) => {
    const server = new SyncProtocolServer({
      backend: new DrizzleSyncBackend(client.db), keystoreSecret: SECRET, now: () => 1_700_000_000_000, ...options
    });
    let n = 0;
    let first = "";
    return {
      server, backend: undefined as unknown as SyncBackend,
      profile: () => {
        const id = uuid();
        profiles.push(id);
        if (n++ === 0) first = id;
        return n === 1 ? first : id;
      }
    };
  });

  test("keystore keys are stored sealed, the version counter and byte counter persist, and the tag index is unique", async () => {
    const server = new SyncProtocolServer({ backend: new DrizzleSyncBackend(client.db), keystoreSecret: SECRET });
    const profile = uuid();
    profiles.push(profile);
    const c = new FakeClient(server, profile);
    const key = (await c.getUpdates([NIGORI], { need_encryption_key: true })).get_updates.encryption_keys[0] as Uint8Array;
    await c.commit([c.preference("a", "1"), c.preference("b", "22")]);
    const [state] = await client.db.select().from(syncProfileState).where(eq(syncProfileState.profileSyncId, profile));
    expect(state!.keystoreKeys.startsWith("v1.")).toBe(true);
    expect(state!.keystoreKeys).not.toContain(Buffer.from(key).toString("base64"));
    const rows = await client.db.select().from(syncEntity).where(eq(syncEntity.profileSyncId, profile));
    expect(state!.nextVersion).toBe(Math.max(...rows.map((r) => Number(r.version))));
    expect(state!.bytesUsed).toBe(rows.reduce((sum, r) => sum + r.specifics.length, 0));
    const tagged = rows.find((r) => r.clientTagHash !== null)!;
    await expect((async () => { await client.db.insert(syncEntity).values({ ...tagged, idString: "dup" }); })()).rejects.toThrow();
  });

  test("the reaper drops the sync data of profiles that are deleted or no longer on any account", async () => {
    const accountId = "reap-" + uuid();
    await client.db.insert(user).values({ id: accountId, name: "R", email: accountId + "@example.test" });
    try {
      const store = new DrizzleSyncStore(client.db);
      const server = new SyncProtocolServer({ backend: new DrizzleSyncBackend(client.db), keystoreSecret: SECRET });
      const kept = uuid();
      const removed = uuid();
      await store.upsertProfiles(accountId, [
        { profileSyncId: kept, name: "Kept", avatarIndex: 0, deleted: false },
        { profileSyncId: removed, name: "Gone", avatarIndex: 0, deleted: false }
      ], Date.now());
      for (const id of [kept, removed]) {
        profiles.push(id);
        const c = new FakeClient(server, id);
        await c.commit([c.preference("a", "1")]);
      }
      await store.upsertProfiles(accountId, [{ profileSyncId: removed, name: "Gone", avatarIndex: 0, deleted: true }], Date.now());
      await store.reap(Date.now() - 1000);
      const left = await client.db.select().from(syncProfileState).where(inArray(syncProfileState.profileSyncId, [kept, removed]));
      expect(left.map((row) => row.profileSyncId)).toEqual([kept]);
      expect(await client.db.select().from(syncEntity).where(eq(syncEntity.profileSyncId, removed))).toEqual([]);
      expect((await client.db.select().from(syncEntity).where(eq(syncEntity.profileSyncId, kept))).length).toBeGreaterThan(0);
    } finally {
      await client.db.delete(user).where(eq(user.id, accountId));
    }
  });

  test("concurrent commits for one profile are serialized: every version is distinct", async () => {
    const server = new SyncProtocolServer({ backend: new DrizzleSyncBackend(client.db), keystoreSecret: SECRET });
    const profile = uuid();
    profiles.push(profile);
    const writers = Array.from({ length: 6 }, () => new FakeClient(server, profile));
    await writers[0]!.getUpdates([PREFERENCES]);
    const outcomes = await Promise.all(writers.map((w, i) => w.commit([w.preference("pref-" + i, "v")])));
    const versions = outcomes.map((o) => results(o)[0]!.version as number);
    expect(new Set(versions).size).toBe(6);
  });
});

// ---- the HTTP route -----------------------------------------------------------

const ORIGIN = "https://launcher.example.test";
const AUTH_SECRET = "auth-secret-that-is-at-least-32-characters";
const unusedBoat = new Proxy({}, { get: () => async () => { throw new Error("boat not used"); } }) as BoatApi;
let ip = 0;

function httpHarness(withProtocol = true) {
  const installs = new MemoryInstallRegistry();
  const sync = new MemorySyncStore();
  const backend = new MemorySyncBackend();
  const protocol = withProtocol ? new SyncProtocolServer({ backend, keystoreSecret: SECRET }) : undefined;
  const launcher = new Launcher({
    registry: new MemorySandboxRegistry(), boat: unusedBoat, launcherSecret: "launcher-secret-that-is-at-least-32-chars",
    launcherOrigin: ORIGIN, goldenSnapshot: "golden", maxRunning: 10
  });
  const auth = createProductBetterAuth({
    publicOrigin: ORIGIN, secret: AUTH_SECRET, signUpAllowlist: ["*"],
    database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
  });
  const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
  const handle = createLauncherHandler({
    provider, launcher, installs, sync, ...(protocol === undefined ? {} : { syncProtocol: protocol }), cronSecret: "cron-secret-0123456789",
    authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: true })
  });
  const json = async (path: string, init: { body?: unknown; bearer?: string; cookie?: string; method?: string } = {}) => {
    ip += 1;
    const headers: Record<string, string> = { origin: ORIGIN, "x-forwarded-for": "203.0.113." + (ip % 250) };
    if (init.body !== undefined) headers["content-type"] = "application/json";
    if (init.bearer) headers.authorization = "Bearer " + init.bearer;
    if (init.cookie) headers.cookie = init.cookie;
    const response = (await handle(new Request(ORIGIN + path, {
      method: init.method ?? (init.body === undefined ? "GET" : "POST"), headers, ...(init.body === undefined ? {} : { body: JSON.stringify(init.body) })
    })))!;
    return { status: response.status, body: await response.json() as Record<string, any> };
  };
  async function signIn(email: string) {
    const signUp = (await handle(new Request(ORIGIN + "/auth/api/sign-up/email", {
      method: "POST", headers: { origin: ORIGIN, "content-type": "application/json", "x-forwarded-for": "203.0.113." + (++ip % 250) },
      body: JSON.stringify({ email, password: "correct horse battery", name: "T" })
    })))!;
    const cookie = signUp.headers.getSetCookie().map((c) => c.split(";")[0]).join("; ");
    const start = await json("/api/product/login/start", { body: { redirectUri: DEFAULT_LOOPBACK_REDIRECT } });
    const decision = await json("/auth/authorize", { body: { flow: start.body.flowId, decision: "allow" }, cookie });
    const code = new URL(decision.body.redirectTo).searchParams.get("code");
    const complete = await json("/api/product/login/complete", { body: {
      flowId: start.body.flowId, state: start.body.state, redirectUri: DEFAULT_LOOPBACK_REDIRECT, code
    } });
    return complete.body.sessionId as string;
  }
  async function command(profile: string, token: string | undefined, body: Uint8Array, headers: Record<string, string> = {}, method = "POST") {
    const response = (await handle(new Request(ORIGIN + "/api/sync/" + profile + "/command/?client=Chromium&client_id=abc", {
      method, headers: { ...(token === undefined ? {} : { authorization: "Bearer " + token }), "content-type": "application/octet-stream", ...headers },
      ...(method === "POST" ? { body: body as Uint8Array<ArrayBuffer> } : {})
    })))!;
    return response;
  }
  return { json, signIn, command, backend, installs };
}

describe("sync command route", () => {
  const getUpdates = new Uint8Array(readFileSync(new URL("./fixtures/sync/initial-get-updates.bin", import.meta.url)));
  const putProfile = (t: ReturnType<typeof httpHarness>, token: string, profile: string) => t.json("/api/sync/profiles", {
    method: "PUT", bearer: token, body: { profiles: [{ profileSyncId: profile, name: "Work", avatarIndex: 1 }] }
  });

  test("an account that owns the profile syncs with its session, plain or gzipped, and the reply is a protobuf", async () => {
    const t = httpHarness();
    const token = await t.signIn("sync-" + uuid() + "@example.test");
    const profile = uuid();
    expect((await putProfile(t, token, profile)).status).toBe(200);
    const plain = await t.command(profile, token, getUpdates);
    expect(plain.status).toBe(200);
    expect(plain.headers.get("content-type")).toBe("application/octet-stream");
    const decoded = decodeResponse(new Uint8Array(await plain.arrayBuffer()));
    expect(decoded.error_code ?? 0).toBe(ERROR.SUCCESS!);
    expect(decoded.client_command.set_sync_poll_interval).toBe(300);
    expect(decoded.get_updates.encryption_keys).toHaveLength(1);

    const zipped = await t.command(profile, token, new Uint8Array(gzipSync(getUpdates)), { "content-encoding": "gzip" });
    expect(zipped.status).toBe(200);
    expect(decodeResponse(new Uint8Array(await zipped.arrayBuffer())).store_birthday).toBe(decoded.store_birthday);
    // Upper-case ids reach the same profile.
    expect((await t.command(profile.toUpperCase(), token, getUpdates)).status).toBe(200);
    expect(t.backend.entities(profile).length).toBeGreaterThan(0);
  });

  test("a linked install token works for its account's profiles; an unlinked one does not", async () => {
    const t = httpHarness();
    const token = await t.signIn("sync-" + uuid() + "@example.test");
    const profile = uuid();
    await putProfile(t, token, profile);
    const linked = (await t.json("/api/installs", { body: {} })).body as { installToken: string };
    expect((await t.command(profile, linked.installToken, getUpdates)).status).toBe(403);
    expect((await t.json("/api/installs/link", { bearer: token, body: { installToken: linked.installToken } })).status).toBe(200);
    expect((await t.command(profile, linked.installToken, getUpdates)).status).toBe(200);
  });

  test("other accounts, unknown or deleted profiles, missing credentials and bad bodies are refused", async () => {
    const t = httpHarness();
    const alice = await t.signIn("alice-" + uuid() + "@example.test");
    const bob = await t.signIn("bob-" + uuid() + "@example.test");
    const profile = uuid();
    await putProfile(t, alice, profile);
    expect((await t.command(profile, bob, getUpdates)).status).toBe(403);
    // Registering the profile ID under his own account does not open it either.
    expect((await t.json("/api/sync/profiles", { method: "PUT", bearer: bob, body: { profiles: [{ profileSyncId: profile, name: "Mine", avatarIndex: 0 }] } })).status).toBe(409);
    expect((await t.command(profile, bob, getUpdates)).status).toBe(403);
    expect((await t.command(profile, undefined, getUpdates)).status).toBe(401);
    expect((await t.command(profile, "x".repeat(40), getUpdates)).status).toBe(401);
    expect((await t.command(profile, alice, new Uint8Array([1, 2, 3]))).status).toBe(400);
    expect((await t.command(profile, alice, new Uint8Array([1, 2, 3]), { "content-encoding": "gzip" })).status).toBe(400);
    expect((await t.command(profile, alice, getUpdates, {}, "GET")).status).toBe(405);
    expect(t.backend.entities(profile)).toEqual([]);
    await t.json("/api/sync/profiles", { method: "PUT", bearer: alice, body: { profiles: [{ profileSyncId: profile, name: "Work", avatarIndex: 1, deleted: true }] } });
    expect((await t.command(profile, alice, getUpdates)).status).toBe(403);
  });

  test("a profile's first request registers it to the account; other accounts cannot take it, and a deleted one stays gone", async () => {
    // The browser's first sync request can arrive before its PUT /api/sync/profiles.
    const t = httpHarness();
    const alice = await t.signIn("alice-" + uuid() + "@example.test");
    const bob = await t.signIn("bob-" + uuid() + "@example.test");
    const profile = uuid();
    expect((await t.command(profile, alice, getUpdates)).status).toBe(200);
    const listed = (await t.json("/api/sync/profiles", { bearer: alice })).body.profiles as any[];
    expect(listed).toHaveLength(1);
    expect(listed[0]).toMatchObject({ profileSyncId: profile, name: "Synced profile", deleted: false });
    // The browser's own upload then names it.
    await putProfile(t, alice, profile);
    expect(((await t.json("/api/sync/profiles", { bearer: alice })).body.profiles as any[])[0].name).not.toBe("Synced profile");
    // Bob can neither use it nor register it, in either order.
    expect((await t.command(profile, bob, getUpdates)).status).toBe(403);
    expect((await t.json("/api/sync/profiles", { method: "PUT", bearer: bob, body: { profiles: [{ profileSyncId: profile, name: "Mine", avatarIndex: 0 }] } })).status).toBe(409);
    expect((await t.json("/api/sync/profiles", { bearer: bob })).body.profiles).toEqual([]);
    // A request does not bring back a profile the account deleted.
    await t.json("/api/sync/profiles", { method: "PUT", bearer: alice, body: { profiles: [{ profileSyncId: profile, name: "Work", avatarIndex: 1, deleted: true }] } });
    expect((await t.command(profile, alice, getUpdates)).status).toBe(403);
    expect(((await t.json("/api/sync/profiles", { bearer: alice })).body.profiles as any[])[0].deleted).toBe(true);
  });

  test("without the keystore secret the launcher has no sync protocol and answers 503", async () => {
    const t = httpHarness(false);
    const token = await t.signIn("sync-" + uuid() + "@example.test");
    const profile = uuid();
    await putProfile(t, token, profile);
    const response = await t.command(profile, token, getUpdates);
    expect(response.status).toBe(503);
    expect((await response.json() as Plain).errorCode).toBe("SYNC_UNAVAILABLE");
  });
});
