import { defineConfig } from "astro/config";
import sitemap from "@astrojs/sitemap";

export default defineConfig({
  site: "https://cloudchromium.w3dev.app",
  trailingSlash: "always",
  integrations: [sitemap()],
});
