// Stands for a compiled program's hidden guardian subcommand.
import { writeFileSync } from "node:fs";
import process from "node:process";
import { runChromiumGuardian } from "../../src/chromium-guardian";

const [marker, ...args] = process.argv.slice(2);
writeFileSync(marker!, "ran");
process.exitCode = await runChromiumGuardian(args);
