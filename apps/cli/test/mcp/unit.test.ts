import { expect, test } from "bun:test";
import { deflateRawSync } from "node:zlib";
import { ContractErrorException } from "../../../../packages/contracts/src";
import { HttpCommandTransportError } from "../../../../packages/sdk/src";
import { extractBridge } from "../../src/mcp/bridge";
import { McpToolError, normalizeError, receiptError } from "../../src/mcp/errors";
import { agentExpression } from "../../src/mcp/page-agent";
import { assignReferences, formatSnapshot } from "../../src/mcp/snapshot";
import type { EnumeratedElement } from "../../src/mcp/page-agent";

const el = (id: string, role: string, name: string, extra: Partial<EnumeratedElement> = {}): EnumeratedElement =>
  ({ id, role, name, tag: "input", ...extra });

function bridgeNodes(token: string, payload: unknown, size = 40) {
  const encoded = deflateRawSync(Buffer.from(JSON.stringify(payload))).toString("base64");
  const count = Math.ceil(encoded.length / size);
  return Array.from({ length: count }, (_, index) => ({
    role: "note", depth: 4,
    name: `ccb:${token}:${index}:${count}:${encoded.slice(index * size, (index + 1) * size)}`
  }));
}

test("form labels reach the snapshot with their refs (Executor Browse issue 15)", () => {
  const nodes = [
    { role: "RootWebArea", name: "Form", depth: 0 },
    { role: "LabelText", depth: 3 },
    { role: "StaticText", name: "First", depth: 4 },
    { role: "InlineTextBox", name: "First", depth: 5 },
    { role: "textbox", name: "First", depth: 3 },
    { role: "textbox", name: "Last", depth: 4 },
    { role: "textbox", name: "Email", depth: 3 }
  ];
  const result = formatSnapshot(nodes, [el("e1", "textbox", "First"), el("e2", "textbox", "Last"), el("e3", "textbox", "Email")], { truncated: false });
  expect(result.text).toContain('- textbox "First" [ref=e1]');
  expect(result.text).toContain('- textbox "Last" [ref=e2]');
  expect(result.text).toContain('- textbox "Email" [ref=e3]');
  // The label's own text is not repeated next to its field.
  expect(result.text).not.toContain('text "First"');
  expect(result.elements.map((entry) => entry.ref)).toEqual(["e1", "e2", "e3"]);
});

test("references are matched by role, name and order, and only when the counts agree", () => {
  const nodes = [
    { role: "button", name: "Save", depth: 1 },
    { role: "button", name: "Save", depth: 1 },
    { role: "link", name: "Home", depth: 1 }
  ];
  const twoButtons = [el("e7", "button", "Save"), el("e8", "button", "Save"), el("e9", "link", "Home")];
  const exact = assignReferences(nodes, twoButtons);
  expect([...exact.refs.entries()].map(([index, element]) => [index, element.id])).toEqual([[0, "e7"], [1, "e8"], [2, "e9"]]);
  expect(exact.withoutRef).toBe(0);

  // The page agent saw one "Save" button but the browser reports two: a guess could click the wrong one.
  const mismatch = assignReferences(nodes, [el("e7", "button", "Save"), el("e9", "link", "Home")]);
  expect([...mismatch.refs.values()].map((element) => element.id)).toEqual(["e9"]);
  expect(mismatch.withoutRef).toBe(2);
  expect(formatSnapshot(nodes, [el("e7", "button", "Save"), el("e9", "link", "Home")], { truncated: false }).text)
    .toContain("have no ref");
});

test("select options, values and checked state are listed, and passwords never are", () => {
  const nodes = [
    { role: "combobox", name: "Role", depth: 1 },
    { role: "textbox", name: "Secret", depth: 1 },
    { role: "checkbox", name: "Agree", depth: 1 }
  ];
  const text = formatSnapshot(nodes, [
    el("e1", "combobox", "Role", { tag: "select", options: [{ value: "", label: "Choose", selected: true }, { value: "dev", label: "Developer", selected: false }] }),
    el("e2", "textbox", "Secret", { type: "password", value: "(hidden)" }),
    el("e3", "checkbox", "Agree", { type: "checkbox", checked: true })
  ], { truncated: false }).text;
  expect(text).toContain('options=[*"Choose", "Developer=dev"]');
  expect(text).toContain('value="(hidden)"');
  expect(text).toContain("checked");
});

test("the bridge decodes the page's data and removes its own nodes from the outline", () => {
  const nodes = [
    { role: "RootWebArea", name: "T", depth: 0 },
    { role: "group", depth: 3 },
    ...bridgeNodes("abc123", { elements: [{ id: "e1" }], note: "wörld" }),
    ...bridgeNodes("zzzzzz", { stale: true }),
    { role: "button", name: "Go", depth: 3 }
  ];
  const read = extractBridge<{ elements: Array<{ id: string }>; note: string }>(nodes, "abc123");
  expect(read.payload).toEqual({ elements: [{ id: "e1" }], note: "wörld" });
  expect(read.nodes.map((node) => node.role)).toEqual(["RootWebArea", "button"]);
});

test("another task's bridge box on the same page is dropped whole and does not disturb this task's read", () => {
  const box = (token: string, payload: unknown) => [
    { role: "group", depth: 3 }, ...bridgeNodes(token, payload).map((node) => ({ ...node, depth: 4 }))
  ];
  const nodes = [
    { role: "RootWebArea", name: "Page", depth: 0 },
    { role: "group", depth: 1 },
    { role: "button", name: "Go", depth: 2 },
    ...box("other1", { elements: [{ id: "x" }] }),
    ...box("mine22", { logs: ["ok"] }),
    { role: "link", name: "Home", depth: 1 }
  ];
  const read = extractBridge<{ logs: string[] }>(nodes, "mine22");
  expect(read.payload).toEqual({ logs: ["ok"] });
  expect(read.nodes.map((node) => node.role)).toEqual(["RootWebArea", "group", "button", "link"]);
});

test("a bridge with a missing part is treated as unreadable, not as partial data", () => {
  const parts = bridgeNodes("abc123", { big: Array.from({ length: 200 }, (_, index) => (index * 7919) % 1013).join(",") }, 30);
  expect(parts.length).toBeGreaterThan(2);
  expect(extractBridge([parts[0]!, parts[2]!], "abc123").payload).toBeUndefined();
  expect(extractBridge([], "abc123").payload).toBeUndefined();
});

test("the page script is a self-contained expression", () => {
  const expression = agentExpression({ ns: "n1", op: "mark", mark: "m1", purpose: "click", target: { ref: "e3" } });
  expect(() => new Function("return " + expression)).not.toThrow();
  expect(expression).toContain('"op":"mark"');
  expect(expression).toContain('"ns":"n1"');
});

test("failed receipts become errors that say what happened and what to do", () => {
  const stale = receiptError({ requestId: "r", status: "failed", errorCode: "REF_STALE", runtimeGeneration: 1 }, "Clicking ref e1");
  expect(stale.code).toBe("REF_STALE");
  expect(stale.render()).toContain("page_snapshot");
  const unknown = receiptError({ requestId: "r", status: "unknown", runtimeGeneration: 1 }, "Typing");
  expect(unknown.code).toBe("OUTCOME_UNKNOWN");
  expect(receiptError({ requestId: "r", status: "cancelled", runtimeGeneration: 1 }, "Typing").code).toBe("OUTCOME_UNKNOWN");
});

test("transport and network failures are named, never raised as crashes", () => {
  expect(normalizeError(new HttpCommandTransportError(401, {}), "Opening").code).toBe("ENDPOINT_REJECTED");
  expect(normalizeError(new HttpCommandTransportError(403, { errorCode: "NOT_AUTHORIZED" }), "Opening").code).toBe("NOT_AUTHORIZED");
  expect(normalizeError(new HttpCommandTransportError(500, undefined), "Opening").message).toContain("HTTP 500");
  expect(normalizeError(new TypeError("fetch failed"), "Opening").code).toBe("ENDPOINT_UNREACHABLE");
  expect(normalizeError(new ContractErrorException("LEASE_STALE", "old"), "Opening").code).toBe("LEASE_STALE");
  expect(normalizeError(new Error("strange"), "Opening")).toBeInstanceOf(McpToolError);
  expect(normalizeError(new Error("strange"), "Opening").code).toBe("INTERNAL");
});

test("an outline of the local browser shows whole paragraphs", () => {
  const paragraph = "The engine weaves patterns. ".repeat(40).trim();
  const nodes = [
    { role: "rootWebArea", name: "Article", depth: 0 },
    { role: "paragraph", name: "", depth: 1 },
    { role: "staticText", name: paragraph, depth: 2 },
    { role: "cell", name: paragraph, depth: 1 },
    { role: "staticText", name: paragraph, depth: 2 },
    { role: "staticText", name: "y".repeat(5000), depth: 1 }
  ];
  const outline = (many: typeof nodes) => formatSnapshot(many, [], { truncated: false, local: new Map() }).text;
  const text = outline(nodes);
  // The cell's name is cut, so its text is not left out as a repetition.
  expect(text.split('text "' + paragraph + '"').length).toBe(3);
  expect(text).toContain('cell "' + paragraph.slice(0, 160) + '..."');
  expect(text).toContain('"' + "y".repeat(2000) + '..."');
  // The icon can be the only thing to click; its shapes say nothing.
  expect(outline([{ role: "image", name: "", depth: 0 }, { role: "graphicsObject", name: "", depth: 1 },
    { role: "graphicsObject", name: "Star", depth: 1 }])).toBe('- image\n  - graphicsObject "Star"');
  const long = outline(Array.from({ length: 300 }, () => nodes[5]!));
  expect(long.length).toBeLessThan(83_000);
  expect(long).toContain("Notes: Outline cut at 80000 characters");
});
