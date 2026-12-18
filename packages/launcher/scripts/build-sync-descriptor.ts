// Regenerates proto/sync-descriptor.json from proto/sync/*.proto.
//   bun packages/launcher/scripts/build-sync-descriptor.ts
import { writeFileSync } from "node:fs";
import protobuf from "protobufjs";

const PREFIX = "components/sync/protocol/";
export const protoDirectory = new URL("../proto/sync/", import.meta.url).pathname;

export async function loadSyncProtoSources(): Promise<protobuf.Root> {
  const root = new protobuf.Root();
  root.resolvePath = (_origin, target) => target.startsWith(PREFIX) ? protoDirectory + target.slice(PREFIX.length) : target;
  await root.load(protoDirectory + "sync.proto", { keepCase: true });
  return root;
}

/** JSON with sorted object keys: files load in no fixed order, the descriptor must not depend on it. */
export function canonicalJson(value: unknown): string {
  const sort = (node: unknown): unknown => {
    if (Array.isArray(node)) return node.map(sort);
    if (typeof node === "object" && node !== null) {
      return Object.fromEntries(Object.entries(node).sort(([a], [b]) => (a < b ? -1 : a > b ? 1 : 0)).map(([k, v]) => [k, sort(v)]));
    }
    return node;
  };
  return JSON.stringify(sort(value)) + "\n";
}

if (import.meta.main) {
  const root = await loadSyncProtoSources();
  const target = new URL("../proto/sync-descriptor.json", import.meta.url).pathname;
  writeFileSync(target, canonicalJson(root.toJSON({ keepComments: false })));
  console.log("wrote " + target);
}
