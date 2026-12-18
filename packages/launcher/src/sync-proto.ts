import protobuf from "protobufjs";
import descriptor from "../proto/sync-descriptor.json";

/**
 * Chromium's sync protocol, loaded from the descriptor generated from the
 * copied `.proto` files (proto/sync). `EntitySpecifics` is opaque: the fields
 * `SyncEntity.specifics` and `SyncEntity.unique_position` are declared as
 * `bytes`, which has the same wire format as the embedded messages. The server
 * only ever reads the data type, which is the field number of the one field set
 * inside the specifics.
 */
export interface SyncProtocol {
  root: protobuf.Root;
  clientToServerMessage: protobuf.Type;
  clientToServerResponse: protobuf.Type;
  entitySpecifics: protobuf.Type;
  /** Field numbers of EntitySpecifics (the data types the protocol knows). */
  dataTypes: ReadonlySet<number>;
  errorType: Record<string, number>;
  responseType: Record<string, number>;
  messageContents: Record<string, number>;
}

/** Replaces the message-typed fields of `SyncEntity` that the server keeps opaque. */
export function patchOpaqueFields(root: protobuf.Root): void {
  const entity = root.lookupType("sync_pb.SyncEntity");
  for (const name of ["specifics", "unique_position"]) {
    const field = entity.fields[name];
    if (field === undefined) {
      throw new Error("sync_proto_field_missing:" + name);
    }
    entity.remove(field);
    entity.add(new protobuf.Field(name, field.id, "bytes", "optional"));
  }
}

export function loadSyncProtocolFromRoot(root: protobuf.Root): SyncProtocol {
  patchOpaqueFields(root);
  const entitySpecifics = root.lookupType("sync_pb.EntitySpecifics");
  const values = (path: string) => root.lookupEnum(path).values as Record<string, number>;
  return {
    root,
    clientToServerMessage: root.lookupType("sync_pb.ClientToServerMessage"),
    clientToServerResponse: root.lookupType("sync_pb.ClientToServerResponse"),
    entitySpecifics,
    dataTypes: new Set(Object.values(entitySpecifics.fields).map((field) => field.id)),
    errorType: values("sync_pb.SyncEnums.ErrorType"),
    responseType: values("sync_pb.CommitResponse.ResponseType"),
    messageContents: values("sync_pb.ClientToServerMessage.Contents")
  };
}

let cached: SyncProtocol | undefined;

export function syncProtocol(): SyncProtocol {
  cached ??= loadSyncProtocolFromRoot(protobuf.Root.fromJSON(descriptor as protobuf.INamespace));
  return cached;
}

/** EntitySpecifics.encrypted: the encrypted payload, not a data type. */
const ENCRYPTED_FIELD = 1;

/**
 * The data type (field number) of serialized EntitySpecifics, or 0 when none is
 * set. An encrypted entity (custom passphrase) carries `encrypted` as well as
 * an empty message of its own type; the type is the latter.
 */
export function dataTypeOfSpecifics(specifics: Uint8Array, known: ReadonlySet<number> = syncProtocol().dataTypes): number {
  const reader = protobuf.Reader.create(specifics);
  try {
    while (reader.pos < reader.len) {
      const tag = reader.uint32();
      const field = tag >>> 3;
      const wire = tag & 7;
      if (wire === 2 && field !== ENCRYPTED_FIELD && known.has(field)) {
        return field;
      }
      reader.skipType(wire);
    }
  } catch {
    return 0;
  }
  return 0;
}

/** Serialized EntitySpecifics with the given data type's message present and empty. */
export function emptySpecificsFor(dataType: number): Uint8Array {
  const writer = protobuf.Writer.create();
  writer.uint32((dataType << 3) | 2).uint32(0);
  return writer.finish();
}
