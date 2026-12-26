// The machine program for the browser's own-computer tests
// (machines/machine_browsertest.cc): the program as shipped, with what a test on
// one computer needs replaced. It listens on 127.0.0.1, takes every caller for
// one Tailscale login, can be given another clock and port, and its browser
// reaches nothing but this computer.
//
// Compile it with `infra/machine/build.sh <output> <this file>` and give the
// tests the output in CLOUD_CHROME_TEST_MACHINE.
import { readFileSync } from "node:fs";
import process from "node:process";
import { main } from "../../apps/machine/src/program";
import { ChromiumRuntime } from "../../services/control-plane/src/chromium-runtime";

/** This computer's time, ahead by the milliseconds in a file when a test names one. */
function clock(): number {
  const file = process.env.CC_TEST_CLOCK_OFFSET_FILE;
  if (file === undefined) return Date.now();
  try {
    return Date.now() + (Number(readFileSync(file, "utf8")) || 0);
  } catch {
    return Date.now();
  }
}

const code = await main(process.argv.slice(2), {
  allowRoot: true,
  // Never the control socket of a service that really runs on this computer.
  runUserRoot: "/nonexistent",
  machine: {
    listenAddress: () => "127.0.0.1",
    addressCheckMs: 500,
    // Any free port the first time and kept from then on, unless a test says.
    port: Number(process.env.CC_TEST_PORT ?? 0),
    lookupCaller: async () => ({ login: "owner@example.test" }),
    isOwnAddress: () => false,
    noSandbox: process.getuid?.() === 0,
    nowMs: clock,
    runtimeFactory: (runtime) => ChromiumRuntime.launch({
      ...runtime,
      extraArguments: [
        ...(runtime.extraArguments ?? []),
        "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1",
        "--disable-background-networking"
      ]
    })
  },
  runTailscale: async (args) => args[0] === "status"
    ? JSON.stringify({ BackendState: "Running", TUN: true })
    : JSON.stringify({ ShieldsUp: false, NetfilterMode: 2 })
});
if (process.argv[2] === "__guardian") process.exitCode = code;
else process.exit(code);
