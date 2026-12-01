import { spawn } from "node:child_process";
import { writeFile } from "node:fs/promises";
import process from "node:process";

// Keep one stubborn descendant alive to exercise forced group shutdown.
const argument = process.argv[2]!;
if (argument !== "--descendant") {
  const child = spawn(process.execPath, [process.argv[1]!, "--descendant"], {
    stdio: "ignore"
  });
  await writeFile(argument, JSON.stringify({ main: process.pid, descendant: child.pid }));
}
process.on("SIGTERM", () => undefined);
setInterval(() => undefined, 500);
