import { serveNativeCommandGate } from "../../tests/fixtures/native-command-gate";

const gate = await serveNativeCommandGate(
  Number(process.env.CLOUD_CHROME_NATIVE_GATE_PORT ?? "8788"),
  process.env.CLOUD_CHROME_NATIVE_GATE_UPSTREAM ?? "http://127.0.0.1:8787",
  process.env.CLOUD_CHROME_NATIVE_GATE_STATE_DIR ?? "/tmp/cloud-chrome-native-gate",
  process.env.CLOUD_CHROME_NATIVE_GATE_ORIGIN ?? "https://127.0.0.1:18443",
);
console.log(JSON.stringify({ service: "cloud-chrome-native-command-gate", port: gate.port }));
const stop = () => { void gate.stop(true); };
process.on("SIGTERM", stop);
process.on("SIGINT", stop);
