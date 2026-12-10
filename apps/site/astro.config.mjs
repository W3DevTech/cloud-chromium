import { defineConfig } from "astro/config";
import sitemap from "@astrojs/sitemap";
import vercel from "@astrojs/vercel";

// Marketing pages stay prerendered. Only the launcher routes under /auth and
// /api run as Vercel functions (they set `prerender = false`).
export default defineConfig({
  site: "https://cloudchromium.w3dev.app",
  trailingSlash: "always",
  adapter: vercel(),
  integrations: [sitemap({ filter: (page) => !/\/(auth|api)\//.test(new URL(page).pathname) })],
});
