import { mkdir, rename, unlink, writeFile } from "node:fs/promises";
import { dirname } from "node:path";

// Writes next to the file and then swaps it in, so nobody reads half a file.
export async function writeAtomic(path, content) {
    await mkdir(dirname(path), { recursive: true });
    const staging = `${path}.${process.pid}.tmp`;
    await writeFile(staging, content, "utf8");
    try {
        await rename(staging, path);
    } catch (error) {
        await unlink(staging).catch(() => {});
        throw error;
    }
}
