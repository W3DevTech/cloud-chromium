// The program as an installed release runs it, with the things a test replaces:
// where releases come from, the system's places, and the three of the loopback
// entry. The test passes them in `CC_TEST_OPTIONS`; the shipped program reads no
// such setting.
import process from "node:process";
import { main, type ProgramOptions } from "../../src/program";

const given = JSON.parse(process.env.CC_TEST_OPTIONS ?? "{}") as Pick<ProgramOptions, "releases" | "places">;

const code = await main(process.argv.slice(2), {
  ...given,
  allowRoot: true,
  // From source the release's script names itself; a compiled test program knows its own file.
  ...(process.env.CC_TEST_PROGRAM === undefined ? {} : { programPath: process.env.CC_TEST_PROGRAM }),
  healthTimeoutMs: 8_000,
  machine: {
    // A service whose Tailscale has no address for it yet.
    listenAddress: () => process.env.CC_TEST_NO_ADDRESS === undefined ? "127.0.0.1" : undefined,
    addressCheckMs: 500,
    port: 0,
    lookupCaller: async () => ({ login: "owner@example.test" }),
    isOwnAddress: () => false,
    noSandbox: process.getuid?.() === 0
  },
  runTailscale: async (args) => args[0] === "status"
    ? JSON.stringify({ BackendState: "Running", TUN: true })
    : JSON.stringify({ ShieldsUp: false, NetfilterMode: 2 })
});
if (process.argv[2] === "__guardian") process.exitCode = code;
else process.exit(code);
