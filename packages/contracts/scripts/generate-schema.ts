import { serializeProtocolSchema } from "../src/schema";

const schemaUrl = new URL("../schema/v1.json", import.meta.url);
await Bun.write(schemaUrl, serializeProtocolSchema());
console.log("Generated " + schemaUrl.pathname);
