import type protobuf from "protobufjs";
import {
  type SyncBackend, type SyncEntityRow, type SyncTransaction, type UpdateQuery
} from "./sync-backend";
import { createKeystoreSealer, KeystoreError, type KeystoreSealer, KEYSTORE_SECRET_MIN_LENGTH } from "./sync-keystore";
import { dataTypeOfSpecifics, emptySpecificsFor, syncProtocol, type SyncProtocol } from "./sync-proto";

/**
 * Chromium sync protocol server (design F). A port of the behaviour of
 * `components/sync/engine/loopback_server/loopback_server.cc`, with a database
 * behind it and the consistency model of the production server:
 *
 * - every entity version comes from one counter per profile; a progress marker
 *   is the highest version the client has seen for its type;
 * - a commit whose version differs from the stored one is a CONFLICT, and so is
 *   creating a client-tagged entity whose tag already exists (unless deleted);
 * - deletions leave tombstones; deleting a bookmark folder tombstones its children;
 * - NIGORI and bookmarks have permanent roots; the three bookmark folders are
 *   created on a client's first bookmark download;
 * - keystore keys are created per profile and returned when the client asks
 *   (`need_encryption_key`) or when the Nigori node is a keystore Nigori;
 * - a profile may store `quotaBytes` of specifics; past that commits get
 *   OVER_QUOTA and the response is THROTTLED for those data types.
 *
 * Entity specifics stay opaque bytes. Only the data type is read from them,
 * plus `passphrase_type` of the Nigori node.
 */
export const SYNC_POLL_INTERVAL_SECONDS = 300;
export const SYNC_QUOTA_BYTES = 200 * 1024 * 1024;
/** Responses stay under this, below Vercel's 4.5 MB body limit. */
export const SYNC_MAX_RESPONSE_BYTES = 4 * 1024 * 1024;
export const SYNC_MAX_GET_UPDATES_ENTITIES = 1000;
export const SYNC_MAX_ENTITY_BYTES = 2 * 1024 * 1024;
export const SYNC_THROTTLE_SECONDS = 600;
const MAX_TREE_DEPTH = 200;
const NIGORI_KEYSTORE_PASSPHRASE = 2;
const ROOT_PARENT = "0";
const UUID = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;

const BOOKMARK_FOLDERS = [
  { tag: "bookmark_bar", name: "Bookmark Bar" },
  { tag: "other_bookmarks", name: "Other Bookmarks" },
  { tag: "synced_bookmarks", name: "Synced Bookmarks" }
];

export class SyncProtocolError extends Error {
  constructor(readonly status: number, readonly code: string, message: string) {
    super(message);
  }
}

export interface SyncProtocolServerOptions {
  backend: SyncBackend;
  /** `CLOUD_CHROME_SYNC_KEYSTORE_SECRET`. Sync refuses to run without it. */
  keystoreSecret: string | undefined;
  quotaBytes?: number;
  maxResponseBytes?: number;
  maxGetUpdatesEntities?: number;
  pollIntervalSeconds?: number;
  now?: () => number;
}

/* eslint-disable @typescript-eslint/no-explicit-any -- decoded protobuf messages are plain objects */
type Wire = Record<string, any>;

interface CommitResult {
  response_type: number;
  id_string?: string;
  version?: number;
  error_message?: string;
}

export class SyncProtocolServer {
  private readonly proto: SyncProtocol = syncProtocol();
  private readonly sealer: Promise<KeystoreSealer>;
  private readonly bookmarks: number;
  private readonly nigori: number;
  private readonly quotaBytes: number;
  private readonly maxResponseBytes: number;
  private readonly maxEntities: number;
  private readonly pollInterval: number;
  private readonly now: () => number;
  private readonly backend: SyncBackend;
  private readonly syncEntity: protobuf.Type;

  constructor(options: SyncProtocolServerOptions) {
    if (options.keystoreSecret === undefined || options.keystoreSecret.length < KEYSTORE_SECRET_MIN_LENGTH) {
      throw new KeystoreError("sync_keystore_secret_missing_or_too_short");
    }
    this.backend = options.backend;
    this.sealer = createKeystoreSealer(options.keystoreSecret);
    this.quotaBytes = options.quotaBytes ?? SYNC_QUOTA_BYTES;
    this.maxResponseBytes = options.maxResponseBytes ?? SYNC_MAX_RESPONSE_BYTES;
    this.maxEntities = options.maxGetUpdatesEntities ?? SYNC_MAX_GET_UPDATES_ENTITIES;
    this.pollInterval = options.pollIntervalSeconds ?? SYNC_POLL_INTERVAL_SECONDS;
    this.now = options.now ?? Date.now;
    this.bookmarks = this.proto.entitySpecifics.fields.bookmark!.id;
    this.nigori = this.proto.entitySpecifics.fields.nigori!.id;
    this.syncEntity = this.proto.root.lookupType("sync_pb.SyncEntity");
  }

  /** Handles one serialized ClientToServerMessage and returns the serialized response. */
  async handle(profileSyncId: string, body: Uint8Array): Promise<Uint8Array> {
    let message: Wire;
    try {
      const type = this.proto.clientToServerMessage;
      message = type.toObject(type.decode(body), { longs: Number, defaults: false });
    } catch {
      throw new SyncProtocolError(400, "INVALID_MESSAGE", "Body is not a ClientToServerMessage");
    }
    const sealer = await this.sealer;
    const response = await this.backend.transaction(profileSyncId, async () => ({
      storeBirthday: String(this.now()),
      keystoreKeys: await sealer.seal(profileSyncId, [sealer.generateKey()])
    }), (tx) => this.dispatch(profileSyncId, tx, message, sealer));
    const type = this.proto.clientToServerResponse;
    return type.encode(type.fromObject(response)).finish();
  }

  private async dispatch(profileSyncId: string, tx: SyncTransaction, message: Wire, sealer: KeystoreSealer): Promise<Wire> {
    await this.ensureRoots(tx);
    const response: Wire = { client_command: { set_sync_poll_interval: this.pollInterval } };
    const contents = message.message_contents;
    if (typeof message.store_birthday === "string" && message.store_birthday !== "" && message.store_birthday !== tx.profile.storeBirthday) {
      // The server's data was reset since this client last synced.
      response.error_code = this.proto.errorType.NOT_MY_BIRTHDAY;
      response.store_birthday = tx.profile.storeBirthday;
      return response;
    }
    if (contents === this.proto.messageContents.GET_UPDATES) {
      response.get_updates = await this.getUpdates(profileSyncId, tx, message.get_updates ?? {}, message.store_birthday ?? "", sealer);
    } else if (contents === this.proto.messageContents.COMMIT) {
      const outcome = await this.commit(tx, message.commit ?? {});
      response.commit = outcome.response;
      if (outcome.throttledTypes.size > 0) {
        response.error_code = this.proto.errorType.THROTTLED;
        response.error = {
          error_type: this.proto.errorType.THROTTLED,
          error_description: "Profile is over its sync storage quota",
          error_data_type_ids: [...outcome.throttledTypes]
        };
        response.client_command.throttle_delay_seconds = SYNC_THROTTLE_SECONDS;
      }
    } else if (contents === this.proto.messageContents.CLEAR_SERVER_DATA) {
      await tx.deleteAll();
      tx.profile.bytesUsed = 0;
      tx.profile.storeBirthday = String(this.now());
      tx.profile.keystoreKeys = await sealer.seal(profileSyncId, [sealer.generateKey()]);
      await this.ensureRoots(tx);
      response.clear_server_data = {};
    } else {
      throw new SyncProtocolError(400, "INVALID_MESSAGE", "Unsupported message_contents");
    }
    if (response.error_code === undefined) {
      response.error_code = this.proto.errorType.SUCCESS;
    }
    response.store_birthday = tx.profile.storeBirthday;
    return response;
  }

  // ---- ids and permanent items -------------------------------------------------

  private idFor(dataType: number, inner: string): string {
    return dataType + "_" + inner;
  }

  private rootTag(dataType: number): string {
    return "google_chrome_" + (dataType === this.nigori ? "nigori" : "bookmarks");
  }

  private async nextVersion(tx: SyncTransaction): Promise<number> {
    tx.profile.nextVersion += 1;
    return tx.profile.nextVersion;
  }

  /** Stores a row, keeping the profile's byte counter right. */
  private async save(tx: SyncTransaction, previous: SyncEntityRow | undefined, row: SyncEntityRow): Promise<void> {
    tx.profile.bytesUsed += row.specifics.length - (previous?.specifics.length ?? 0);
    await tx.put(row);
  }

  private permanent(
    id: string, dataType: number, tag: string, name: string, parentId: string, version: number
  ): SyncEntityRow {
    return {
      idString: id, dataType, parentId, version, ctime: 0, mtime: 0, name, clientTagHash: null, serverDefinedUniqueTag: tag,
      originatorCacheGuid: null, originatorClientItemId: null, folder: true, deleted: false, uniquePosition: null,
      specifics: emptySpecificsFor(dataType)
    };
  }

  private async ensureRoots(tx: SyncTransaction): Promise<void> {
    for (const dataType of [this.nigori, this.bookmarks]) {
      const id = this.idFor(dataType, this.rootTag(dataType));
      if (await tx.get(id) === undefined) {
        const name = dataType === this.nigori ? "Encryption Keys" : "Bookmarks";
        await this.save(tx, undefined, this.permanent(id, dataType, this.rootTag(dataType), name, ROOT_PARENT, await this.nextVersion(tx)));
      }
    }
  }

  private async ensureBookmarkFolders(tx: SyncTransaction): Promise<void> {
    const rootId = this.idFor(this.bookmarks, this.rootTag(this.bookmarks));
    for (const folder of BOOKMARK_FOLDERS) {
      const id = this.idFor(this.bookmarks, folder.tag);
      if (await tx.get(id) === undefined) {
        await this.save(tx, undefined, this.permanent(id, this.bookmarks, folder.tag, folder.name, rootId, await this.nextVersion(tx)));
      }
    }
  }

  // ---- GET_UPDATES -------------------------------------------------------------

  private toWire(row: SyncEntityRow): Wire {
    const entity: Wire = {
      id_string: row.idString, version: row.version, name: row.name, deleted: row.deleted, folder: row.folder,
      specifics: row.specifics
    };
    if (row.parentId !== null && !row.deleted) entity.parent_id_string = row.parentId;
    if (row.clientTagHash !== null) entity.client_tag_hash = row.clientTagHash;
    if (row.serverDefinedUniqueTag !== null) entity.server_defined_unique_tag = row.serverDefinedUniqueTag;
    if (row.originatorCacheGuid !== null) entity.originator_cache_guid = row.originatorCacheGuid;
    if (row.originatorClientItemId !== null) entity.originator_client_item_id = row.originatorClientItemId;
    if (row.uniquePosition !== null && !row.deleted) entity.unique_position = row.uniquePosition;
    if (row.serverDefinedUniqueTag === null) {
      entity.ctime = row.ctime;
      entity.mtime = row.mtime;
    }
    return entity;
  }

  private estimateSize(row: SyncEntityRow): number {
    return row.specifics.length + (row.uniquePosition?.length ?? 0) + 4 * (row.name.length + row.idString.length) +
      (row.parentId?.length ?? 0) + (row.clientTagHash?.length ?? 0) + 160;
  }

  /** The version in a progress-marker token: empty, "<version>" or "<migration>/<version>". */
  private parseToken(bytes: unknown): { empty: boolean; version: number } {
    const token = bytes instanceof Uint8Array ? new TextDecoder().decode(bytes) : "";
    if (token === "") return { empty: true, version: 0 };
    const part = token.includes("/") ? token.slice(token.lastIndexOf("/") + 1) : token;
    const version = Number(part);
    return Number.isSafeInteger(version) && version >= 0 ? { empty: false, version } : { empty: true, version: 0 };
  }

  private async getUpdates(
    profileSyncId: string, tx: SyncTransaction, request: Wire, storeBirthday: string, sealer: KeystoreSealer
  ): Promise<Wire> {
    const markers: Wire[] = request.from_progress_marker ?? [];
    if (markers.length === 0) {
      throw new SyncProtocolError(400, "INVALID_MESSAGE", "GET_UPDATES needs a progress marker");
    }
    // A client with no birthday has synced nothing, so none of its markers can hold a token.
    if (storeBirthday === "" && markers.some((marker) => marker.token instanceof Uint8Array && marker.token.length > 0)) {
      throw new SyncProtocolError(400, "INVALID_MESSAGE", "Progress marker token without a store birthday");
    }
    const requested = new Map<number, { empty: boolean; version: number }>();
    const echoed: Wire[] = [];
    for (const marker of markers) {
      const id = marker.data_type_id as number;
      if (!this.proto.dataTypes.has(id)) {
        echoed.push({ data_type_id: id, ...(marker.token === undefined ? {} : { token: marker.token }) });
      } else if (!requested.has(id)) {
        requested.set(id, this.parseToken(marker.token));
      }
    }
    if (requested.get(this.bookmarks)?.empty === true) {
      await this.ensureBookmarkFolders(tx);
    }
    const queries: UpdateQuery[] = [...requested].map(([dataType, token]) => ({
      dataType, afterVersion: token.version, includeTombstones: !token.empty
    }));
    const rows = await tx.listUpdates(queries, this.maxEntities + 1);
    let truncated = rows.length > this.maxEntities;
    const sent: SyncEntityRow[] = [];
    let size = 0;
    for (const row of rows.slice(0, this.maxEntities)) {
      const rowSize = this.estimateSize(row);
      if (sent.length > 0 && size + rowSize > this.maxResponseBytes) {
        truncated = true;
        break;
      }
      sent.push(row);
      size += rowSize;
    }
    const response: Wire = { entries: sent.map((row) => this.toWire(row)), changes_remaining: 0 };
    if (truncated) {
      response.changes_remaining = Math.max(1, await tx.countUpdates(queries) - sent.length);
    }
    const highest = new Map<number, number>();
    for (const row of sent) {
      highest.set(row.dataType, Math.max(highest.get(row.dataType) ?? 0, row.version));
    }
    response.new_progress_marker = [...requested].map(([dataType, token]): Wire => ({
      data_type_id: dataType, token: Buffer.from(String(Math.max(token.version, highest.get(dataType) ?? 0)))
    })).concat(echoed);
    let sendKeys = request.need_encryption_key === true;
    for (const row of sent) {
      if (row.dataType === this.nigori && this.isKeystoreNigori(row.specifics)) sendKeys = true;
    }
    if (sendKeys) {
      response.encryption_keys = await sealer.open(profileSyncId, tx.profile.keystoreKeys);
    }
    return response;
  }

  private isKeystoreNigori(specifics: Uint8Array): boolean {
    try {
      const type = this.proto.entitySpecifics;
      const decoded = type.toObject(type.decode(specifics), { defaults: false });
      return decoded.nigori?.passphrase_type === NIGORI_KEYSTORE_PASSPHRASE;
    } catch {
      return false;
    }
  }

  // ---- COMMIT ------------------------------------------------------------------

  private async commit(tx: SyncTransaction, commit: Wire): Promise<{ response: Wire; throttledTypes: Set<number> }> {
    const cacheGuid: string = commit.cache_guid ?? "";
    const idMap = new Map<string, string>();
    const throttledTypes = new Set<number>();
    const results: CommitResult[] = [];
    for (const entry of (commit.entries ?? []) as Wire[]) {
      const dataType = entry.specifics === undefined ? 0 : dataTypeOfSpecifics(entry.specifics, this.proto.dataTypes);
      let result: CommitResult;
      try {
        result = await this.commitEntry(tx, entry, dataType, cacheGuid, idMap, throttledTypes);
      } catch (error) {
        if (!(error instanceof EntryError)) throw error;
        result = { response_type: error.responseType, error_message: error.message, ...(error.idString === undefined ? {} : { id_string: error.idString }) };
      }
      results.push(result);
    }
    return { response: { entryResponse: results }, throttledTypes };
  }

  private async commitEntry(
    tx: SyncTransaction, entry: Wire, dataType: number, cacheGuid: string, idMap: Map<string, string>, throttled: Set<number>
  ): Promise<CommitResult> {
    const rt = this.proto.responseType;
    if (dataType === 0) throw new EntryError(rt.INVALID_MESSAGE!, "Specifics are missing or of an unknown type");
    if (typeof entry.id_string !== "string" || entry.id_string === "") throw new EntryError(rt.INVALID_MESSAGE!, "id_string is required");
    const specifics: Uint8Array = entry.specifics;
    if (specifics.length > SYNC_MAX_ENTITY_BYTES) throw new EntryError(rt.INVALID_MESSAGE!, "Entity is too large");
    const existing = await tx.get(entry.id_string);
    const clientVersion: number = entry.version ?? 0;
    const parentRaw: string | undefined = entry.parent_id_string;
    const parentId = parentRaw === undefined ? undefined : idMap.get(parentRaw) ?? parentRaw;

    if (entry.deleted === true) {
      return this.commitDeletion(tx, entry, dataType, existing, clientVersion);
    }
    // Storage quota: growth past the limit is refused; shrinking is always allowed.
    const growth = specifics.length - (existing?.specifics.length ?? 0);
    if (growth > 0 && tx.profile.bytesUsed + growth > this.quotaBytes) {
      throttled.add(dataType);
      return { response_type: rt.OVER_QUOTA!, error_message: "Over the sync storage quota" };
    }
    if (dataType === this.nigori) {
      if (existing === undefined || existing.dataType !== this.nigori || existing.serverDefinedUniqueTag === null) {
        throw new EntryError(rt.INVALID_MESSAGE!, "Nigori can only update the permanent Nigori node");
      }
      if (existing.version !== clientVersion) throw new EntryError(rt.CONFLICT!, "Out of date", existing.idString);
      return this.store(tx, existing, { ...existing, version: await this.nextVersion(tx), specifics });
    }
    if (dataType === this.bookmarks) {
      return this.commitBookmark(tx, entry, existing, clientVersion, parentId, cacheGuid, idMap);
    }
    return this.commitUnique(tx, entry, dataType, existing, clientVersion);
  }

  private async store(tx: SyncTransaction, previous: SyncEntityRow | undefined, row: SyncEntityRow): Promise<CommitResult> {
    await this.save(tx, previous, row);
    return { response_type: this.proto.responseType.SUCCESS!, id_string: row.idString, version: row.version };
  }

  private async commitDeletion(
    tx: SyncTransaction, entry: Wire, dataType: number, existing: SyncEntityRow | undefined, clientVersion: number
  ): Promise<CommitResult> {
    const rt = this.proto.responseType;
    if (clientVersion === 0) throw new EntryError(rt.INVALID_MESSAGE!, "Cannot delete an entity the server never had");
    if (existing === undefined || existing.dataType !== dataType) {
      throw new EntryError(rt.INVALID_MESSAGE!, "Unknown entity");
    }
    if (existing.serverDefinedUniqueTag !== null) throw new EntryError(rt.INVALID_MESSAGE!, "Permanent items cannot be deleted");
    if (existing.version !== clientVersion) throw new EntryError(rt.CONFLICT!, "Out of date", existing.idString);
    if (existing.deleted) {
      return { response_type: rt.SUCCESS!, id_string: existing.idString, version: existing.version };
    }
    const result = await this.store(tx, existing, this.tombstone(existing, await this.nextVersion(tx)));
    if (dataType === this.bookmarks) {
      // A deleted folder takes everything under it along.
      const queue = [existing.idString];
      for (let depth = 0; queue.length > 0 && depth < MAX_TREE_DEPTH * 50; depth += 1) {
        const parent = queue.shift()!;
        for (const child of await tx.children(parent)) {
          await this.save(tx, child, this.tombstone(child, await this.nextVersion(tx)));
          queue.push(child.idString);
        }
      }
    }
    return result;
  }

  private tombstone(row: SyncEntityRow, version: number): SyncEntityRow {
    return { ...row, version, deleted: true, specifics: emptySpecificsFor(row.dataType), uniquePosition: null };
  }

  private async checkParent(tx: SyncTransaction, parentId: string | undefined, selfId: string | undefined): Promise<string> {
    const rt = this.proto.responseType;
    if (parentId === undefined || parentId === "") throw new EntryError(rt.INVALID_MESSAGE!, "parent_id_string is required");
    const parent = await tx.get(parentId);
    if (parent === undefined || parent.dataType !== this.bookmarks || !parent.folder) {
      throw new EntryError(rt.INVALID_MESSAGE!, "Unknown parent folder");
    }
    if (parent.deleted) throw new EntryError(rt.CONFLICT!, "Parent folder was deleted", undefined);
    // A folder may not move under itself.
    let cursor: SyncEntityRow | undefined = parent;
    for (let depth = 0; cursor !== undefined && depth < MAX_TREE_DEPTH; depth += 1) {
      if (cursor.idString === selfId) throw new EntryError(rt.INVALID_MESSAGE!, "A folder cannot move into itself");
      cursor = cursor.parentId === null || cursor.parentId === ROOT_PARENT ? undefined : await tx.get(cursor.parentId);
    }
    return parentId;
  }

  private async commitBookmark(
    tx: SyncTransaction, entry: Wire, existing: SyncEntityRow | undefined, clientVersion: number,
    parentId: string | undefined, cacheGuid: string, idMap: Map<string, string>
  ): Promise<CommitResult> {
    const rt = this.proto.responseType;
    const position: Uint8Array | null = entry.unique_position ?? null;
    const base = {
      dataType: this.bookmarks, name: entry.name ?? "", folder: entry.folder === true, specifics: entry.specifics as Uint8Array,
      ctime: entry.ctime ?? 0, mtime: entry.mtime ?? 0, uniquePosition: position, serverDefinedUniqueTag: null, deleted: false
    };
    if (existing !== undefined) {
      if (existing.dataType !== this.bookmarks) throw new EntryError(rt.INVALID_MESSAGE!, "id belongs to another data type");
      if (existing.serverDefinedUniqueTag !== null) throw new EntryError(rt.INVALID_MESSAGE!, "Permanent folders cannot be changed");
      if (clientVersion === 0) throw new EntryError(rt.INVALID_MESSAGE!, "Existing entities must have a version");
      if (existing.version !== clientVersion) throw new EntryError(rt.CONFLICT!, "Out of date", existing.idString);
      const parent = await this.checkParent(tx, parentId, existing.idString);
      // The client tag is immutable, except when an undeletion starts the entity over.
      const undelete = existing.deleted;
      const tag = undelete ? (entry.client_tag_hash ?? existing.clientTagHash ?? null) || null : existing.clientTagHash;
      if (tag !== null && tag !== existing.clientTagHash) await this.requireFreeTag(tx, this.bookmarks, tag, existing.idString);
      return this.store(tx, existing, {
        ...base, idString: existing.idString, parentId: parent, version: await this.nextVersion(tx), clientTagHash: tag,
        originatorCacheGuid: undelete ? cacheGuid : existing.originatorCacheGuid,
        originatorClientItemId: undelete ? this.innerId(existing.idString) : existing.originatorClientItemId
      });
    }
    const item: string = entry.id_string;
    if (!UUID.test(item)) throw new EntryError(rt.INVALID_MESSAGE!, "Bookmark ids are lowercase UUIDs");
    const id = this.idFor(this.bookmarks, item);
    const previous = await tx.get(id);
    if (previous !== undefined && !previous.deleted) throw new EntryError(rt.CONFLICT!, "Bookmark already exists", id);
    const parent = await this.checkParent(tx, parentId, undefined);
    const tag: string | null = entry.client_tag_hash === undefined || entry.client_tag_hash === "" ? null : entry.client_tag_hash;
    if (tag !== null) await this.requireFreeTag(tx, this.bookmarks, tag, id);
    idMap.set(item, id);
    return this.store(tx, previous, {
      ...base, idString: id, parentId: parent, version: await this.nextVersion(tx), clientTagHash: tag,
      originatorCacheGuid: cacheGuid, originatorClientItemId: item
    });
  }

  private async commitUnique(
    tx: SyncTransaction, entry: Wire, dataType: number, existing: SyncEntityRow | undefined, clientVersion: number
  ): Promise<CommitResult> {
    const rt = this.proto.responseType;
    const hash: string | undefined = entry.client_tag_hash;
    if (hash === undefined || hash === "") throw new EntryError(rt.INVALID_MESSAGE!, "client_tag_hash is required");
    const base = {
      dataType, parentId: null, name: entry.name ?? "", clientTagHash: hash, serverDefinedUniqueTag: null, originatorCacheGuid: null,
      originatorClientItemId: null, folder: false, deleted: false, uniquePosition: null, specifics: entry.specifics as Uint8Array,
      ctime: entry.ctime ?? 0, mtime: entry.mtime ?? 0
    };
    if (clientVersion === 0) {
      const holder = await tx.getByClientTag(dataType, hash) ?? await tx.get(this.idFor(dataType, hash));
      if (holder !== undefined && !holder.deleted) throw new EntryError(rt.CONFLICT!, "Client tag already exists", holder.idString);
      const id = holder?.idString ?? this.idFor(dataType, hash);
      return this.store(tx, holder, { ...base, idString: id, version: await this.nextVersion(tx) });
    }
    if (existing === undefined || existing.dataType !== dataType || existing.serverDefinedUniqueTag !== null) {
      throw new EntryError(rt.INVALID_MESSAGE!, "Unknown entity");
    }
    if (existing.clientTagHash !== hash) throw new EntryError(rt.INVALID_MESSAGE!, "The client tag cannot change");
    if (existing.version !== clientVersion) throw new EntryError(rt.CONFLICT!, "Out of date", existing.idString);
    return this.store(tx, existing, { ...base, idString: existing.idString, version: await this.nextVersion(tx) });
  }

  private async requireFreeTag(tx: SyncTransaction, dataType: number, hash: string, ownId: string): Promise<void> {
    const holder = await tx.getByClientTag(dataType, hash);
    if (holder !== undefined && holder.idString !== ownId) {
      throw new EntryError(this.proto.responseType.CONFLICT!, "Client tag already exists", holder.idString);
    }
  }

  private innerId(id: string): string {
    return id.slice(id.indexOf("_") + 1);
  }
}

class EntryError extends Error {
  constructor(readonly responseType: number, message: string, readonly idString?: string) {
    super(message);
  }
}
