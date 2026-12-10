import type { APIRoute } from "astro";
import { handleLauncherRequest } from "../../server/launcher";

// Launcher routes run on demand; see packages/launcher.
export const prerender = false;

export const ALL: APIRoute = ({ request }) => handleLauncherRequest(request);
