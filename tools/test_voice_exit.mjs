// node --test tools/test_voice_exit.mjs   (build compAInion first, for its HeadAudio files)
// The voice session ends when Studio closes, even while an MCP server is running. A session left behind would keep
// listening for the dictation shortcut, and every one of them pastes the words.
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { once } from "node:events";
import { existsSync } from "node:fs";
import { chmod, copyFile, cp, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

const build = process.env.VOICE_EXIT_BUILD || fileURLToPath(new URL("../build", import.meta.url));
const here = name => fileURLToPath(new URL(name, import.meta.url));
const running = pid => {
    try {
        return process.kill(pid, 0);
    } catch {
        return false;
    }
};

for (const stubborn of [false, true]) {
    test(`ends with Studio while ${stubborn ? "a server that ignores it" : "a server"} is running`,
        async () => {
            const folder = await mkdtemp(join(tmpdir(), "voice-exit-"));
            const started = join(folder, "server.pid");
            // The scripts as they are now, next to the files they need from the build.
            for (const name of ["play_lipsync.mjs", "desktop_agent.mjs", "mcp_client.mjs", "providers.mjs", "shared_files.mjs", "default-character.json"])
                await copyFile(here(`./${name}`), join(folder, name));
            await cp(join(build, "Release", "headaudio"), join(folder, "headaudio"), { recursive: true });
            await writeFile(join(folder, "mcp-enabled.txt"), "on\n");
            await writeFile(join(folder, "mcp.json"), JSON.stringify({ mcpServers: { fake: {
                command: process.execPath, args: [here("./test_mcp_server.mjs")],
                env: { SAVE_PID: started, ...(stubborn ? { STAY_OPEN: "1" } : {}) },
            } } }));
            // cmd.exe stands in for Studio: it skips the arguments before /c and closes after about two seconds. Elsewhere
            // a script does, which needs no arguments.
            const studio = join(folder, "studio.sh");
            await writeFile(studio, "#!/bin/sh\nsleep 2\n");
            await chmod(studio, 0o755);
            const session = spawn(process.execPath, [join(folder, "play_lipsync.mjs"), "--deepseek-chat",
                "--voice-controls", folder, "/c", "ping -n 3 127.0.0.1"], {
                stdio: ["pipe", "ignore", "pipe"], windowsHide: true,
                env: { ...process.env, FISH_API_KEY: "test", DEEPSEEK_API_KEY: "test", WAIFU_MCP_CONFIG: join(folder, "mcp.json"),
                    WAIFU_VIEWER_EXECUTABLE: process.platform === "win32" ? process.env.ComSpec : studio },
            });
            session.stderr.resume();
            const closed = once(session, "exit").then(() => true);
            let timer;
            try {
                const ended = await Promise.race([closed, new Promise(done => { timer = setTimeout(done, 10000, false); })]);
                assert.ok(existsSync(started), "the MCP server never started, so this proves nothing");
                assert.ok(ended, "the voice session was still running after Studio closed");
                assert.ok(!running(Number(await readFile(started, "utf8"))), "the MCP server was left running");
            } finally {
                clearTimeout(timer);
                session.kill();
                if (existsSync(started)) {
                    const pid = Number(await readFile(started, "utf8"));
                    if (running(pid)) process.kill(pid);
                }
                await rm(folder, { recursive: true, force: true, maxRetries: 5 });
            }
        });
}
