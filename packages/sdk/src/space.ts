import type { CommandEnvelope, Receipt } from "@cloud-chrome/contracts";
import { CloudChromeClient } from "./client";

export class SpaceHandle {
  constructor(
    private readonly client: CloudChromeClient,
    readonly spaceId: string,
    readonly epoch: number,
    readonly runtimeGeneration: number
  ) {}

  async goto(url: string): Promise<Receipt> {
    const command: CommandEnvelope<{ url: string }> = {
      protocolVersion: "v1",
      requestId: crypto.randomUUID(),
      spaceId: this.spaceId,
      expectedEpoch: this.epoch,
      expectedRuntimeGeneration: this.runtimeGeneration,
      method: "page.goto",
      params: { url },
      deadlineMs: Date.now() + 15_000
    };
    return this.client.dispatch(command);
  }
}
