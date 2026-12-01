import { constants } from "node:fs";
import { link, open, unlink } from "node:fs/promises";
import { randomUUID } from "node:crypto";
import { join } from "node:path";
import { ContractErrorException } from "@cloud-chrome/contracts";
import type { SpaceRecord } from "./spaces";

export async function bindProfileDirectory(directory: string, space: SpaceRecord): Promise<void> {
  const marker = join(directory, "CloudChromiumSpaceBinding");
  const expected = JSON.stringify([1, space.id, space.teamId, space.ownerId, space.profileRef]);
  const checkExisting = async () => {
    const file = await open(marker, constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK);
    try {
      const metadata = await file.stat();
      if (!metadata.isFile() || metadata.uid !== process.getuid?.() ||
          (metadata.mode & 0o077) !== 0 || metadata.size !== Buffer.byteLength(expected) ||
          await file.readFile("utf8") !== expected) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Profile volume binding does not match the Space");
      }
    } finally {
      await file.close();
    }
  };

  try {
    await checkExisting();
    return;
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code !== "ENOENT") throw error;
  }

  // Publish a fully written marker exclusively, including across worker processes.
  const temp = join(directory, ".cloud-binding-" + randomUUID());
  const file = await open(temp, "wx", 0o600);
  try {
    try {
      await file.writeFile(expected);
      await file.sync();
    } finally {
      await file.close();
    }
    try {
      await link(temp, marker);
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code !== "EEXIST") throw error;
      await checkExisting();
    }
    const parent = await open(directory, "r");
    try {
      await parent.sync();
    } finally {
      await parent.close();
    }
  } finally {
    await unlink(temp);
  }
}
