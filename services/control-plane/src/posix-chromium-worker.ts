// The guardian as a script of its own, started through `flock` by the launcher.
import process from "node:process";
import { runChromiumGuardian } from "./chromium-guardian";

process.exitCode = await runChromiumGuardian(process.argv.slice(2)).catch(() => 1);
