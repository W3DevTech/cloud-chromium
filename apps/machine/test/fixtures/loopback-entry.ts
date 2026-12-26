// The program with the three things a test replaces: the address it listens on,
// who Tailscale says is calling, and which addresses are this computer's own.
// Everything else is the program as shipped, also when compiled from this file.
import process from "node:process";
import { main } from "../../src/program";

export const LOOPBACK_LOGIN = "owner@example.test";

const code = await main(process.argv.slice(2), {
  allowRoot: true,
  machine: {
    listenAddress: () => "127.0.0.1",
    addressCheckMs: 500,
    // Any free port the first time; kept from then on, as the default one is.
    port: 0,
    lookupCaller: async () => ({ login: LOOPBACK_LOGIN }),
    isOwnAddress: () => false,
    noSandbox: process.getuid?.() === 0
  },
  runTailscale: async (args) => args[0] === "status"
    ? JSON.stringify({ BackendState: "Running", TUN: true })
    : JSON.stringify({ ShieldsUp: false, NetfilterMode: 2 })
});
if (process.argv[2] === "__guardian") process.exitCode = code;
else process.exit(code);
