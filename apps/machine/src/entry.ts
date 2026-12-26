import process from "node:process";
import { main } from "./program";

const code = await main(process.argv.slice(2));
// The guardian ends by itself once its output is written; the service and the
// commands are done when `main` is, whatever handle is still open.
if (process.argv[2] === "__guardian") process.exitCode = code;
else process.exit(code);
