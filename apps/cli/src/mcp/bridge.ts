import { inflateRawSync } from "node:zlib";
import type { AccessibilitySnapshotNode } from "../../../../packages/contracts/src";
import { BRIDGE_PREFIX } from "./page-agent";

export interface BridgeRead<T> {
  /** The decoded payload, or undefined when the page did not carry the token's nodes. */
  payload: T | undefined;
  /** The accessibility nodes of the page itself, without the transient bridge nodes. */
  nodes: AccessibilitySnapshotNode[];
}

/**
 * Pull the data the page agent wrote into transient accessibility nodes out of
 * a page snapshot (see page-agent.ts). Nodes of other tokens are dropped too,
 * so a stale bridge, or another task's bridge on the same page, never shows up
 * as page content.
 */
export function extractBridge<T>(
  nodes: readonly AccessibilitySnapshotNode[],
  token: string
): BridgeRead<T> {
  const parts: Array<{ index: number; total: number; data: string }> = [];
  const rest: AccessibilitySnapshotNode[] = [];
  const prefix = BRIDGE_PREFIX + token + ":";
  for (let position = 0; position < nodes.length; position += 1) {
    const node = nodes[position]!;
    if (node.role !== "note" || !node.name?.startsWith(BRIDGE_PREFIX)) {
      rest.push(node);
      continue;
    }
    if (node.name.startsWith(prefix)) {
      const fields = node.name.slice(prefix.length).split(":");
      const index = Number(fields[0]);
      const total = Number(fields[1]);
      if (Number.isInteger(index) && Number.isInteger(total) && fields.length >= 3) {
        parts.push({ index, total, data: fields.slice(2).join(":") });
      }
    }
    // Drop the unnamed wrapper that holds a box of notes: it is the node right before the box's first
    // note. Boxes of other tasks on the same page are dropped the same way.
    const wrapper = rest[rest.length - 1];
    if (wrapper !== undefined && nodes[position - 1] === wrapper && wrapper.role === "group" &&
      wrapper.name === undefined && wrapper.depth === (node.depth ?? 1) - 1) {
      rest.pop();
    }
  }
  if (parts.length === 0) {
    return { payload: undefined, nodes: rest };
  }
  parts.sort((a, b) => a.index - b.index);
  const total = parts[0]!.total;
  if (parts.length !== total || parts.some((part, index) => part.index !== index || part.total !== total)) {
    return { payload: undefined, nodes: rest };
  }
  try {
    const packed = Buffer.from(parts.map((part) => part.data).join(""), "base64");
    return { payload: JSON.parse(inflateRawSync(packed).toString("utf8")) as T, nodes: rest };
  } catch {
    return { payload: undefined, nodes: rest };
  }
}
