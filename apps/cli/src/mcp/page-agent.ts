/**
 * The page script of the MCP tools. It lives in packages/contracts because the control plane runs the same
 * script for the typed element commands (page.element_*), so both endpoints name and refuse things alike.
 */
export * from "../../../../packages/contracts/src/page-agent";
