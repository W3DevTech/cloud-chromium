import type { CommandEnvelope, Receipt } from "@cloud-chrome/contracts";

export interface CommandTransport {
  send<TParams>(command: CommandEnvelope<TParams>): Promise<Receipt>;
}

export class CloudChromeClient {
  constructor(private readonly transport: CommandTransport) {}

  async dispatch<TParams>(command: CommandEnvelope<TParams>): Promise<Receipt> {
    return this.transport.send(command);
  }
}
