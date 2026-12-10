// Run the launcher as a standalone Bun server (development and tests).
// Production runs the same handler inside the site's Vercel functions.
import { launcherFromEnvironment } from "./config";

const service = launcherFromEnvironment(process.env, { maxConnections: 5 });
const port = Number(process.env.PORT ?? 8788);
const server = Bun.serve({
  hostname: process.env.HOST ?? "127.0.0.1",
  port,
  async fetch(request) {
    return await service.handle(request) ?? new Response("Not found", { status: 404 });
  }
});
console.log(JSON.stringify({ service: "cloudchromium-launcher", url: server.url.href }));
for (const signal of ["SIGINT", "SIGTERM"] as const) {
  process.once(signal, () => {
    void server.stop().then(service.close).finally(() => process.exit(0));
  });
}
