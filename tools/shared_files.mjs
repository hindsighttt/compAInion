import { readFileSync } from "node:fs";
import { mkdir, rename, unlink, writeFile } from "node:fs/promises";
import { dirname } from "node:path";

// Who the app comes with: her name, voice, model and looks. Studio is built with the same file.
export const defaultCharacter = JSON.parse(readFileSync(new URL("./default-character.json", import.meta.url), "utf8"));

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
