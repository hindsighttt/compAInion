// node tools/test_mcp_client.mjs
import assert from "node:assert/strict";
import { mkdtemp, readFile, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { McpManager } from "./mcp_client.mjs";

const directory = await mkdtemp(join(tmpdir(), "mcp-test-"));
const configPath = join(directory, "mcp.json");
const manager = new McpManager({ configPath, settingsPath: join(directory, "settings.txt"), statusPath: join(directory, "status.txt") });
const server = fileURLToPath(new URL("./test_mcp_server.mjs", import.meta.url));

// Nothing configured.
await manager.sync(true);
assert.deepEqual(manager.toolDefs(), []);

// She adds a server: declined, then approved.
let asked;
let prompted;
const decline = async (summary, prompt) => { asked = summary; prompted = prompt; return false; };
const approve = async () => true;
const args = { name: "fake", command: process.execPath, args: [server] };
assert.equal((await manager.handleManagement("add_mcp_server", args, decline)).approved, false);
assert.match(asked, /fake/);
await assert.rejects(readFile(configPath, "utf8"));
assert.ok((await manager.handleManagement("add_mcp_server", { ...args, name: "bad name!" }, approve)).error);
const added = await manager.handleManagement("add_mcp_server", args, approve);
assert.deepEqual(added.tools, ["echo", "add", "fail"]);
assert.equal((await manager.handleManagement("add_mcp_server", args, approve)).error, "A server named fake already exists");

// Her tools are exposed under safe names and callable.
const names = manager.toolDefs().map(tool => tool.function.name);
assert.deepEqual(names, ["mcp__fake__echo", "mcp__fake__add", "mcp__fake__fail"]);
assert.ok(manager.needsApproval("mcp__fake__echo"));
// Nothing is left out of what the app's prompt shows without saying so.
assert.deepEqual(manager.promptCall("mcp__fake__echo", { text: "hi", n: 2 }),
    { title: "Use \u201cecho\u201d from fake?", allow: "Use tool", block: ["values", [["text", "hi"], ["n", "2"]]] });
const long = manager.promptCall("mcp__fake__echo", { text: "x".repeat(20005), after: "hidden" }).block[1];
assert.match(long[0][1], /\[5 more characters\]$/);
assert.equal(long[1][1], "\n[6 more characters]");
assert.deepEqual(await manager.call("mcp__fake__echo", { text: "hi" }), { result: "hi" });
assert.deepEqual(await manager.call("mcp__fake__add", { a: 2, b: 3 }), { result: "5" });
assert.deepEqual(await manager.call("mcp__fake__fail", {}), { error: "nope" });

// Status file and Studio overrides.
assert.match(await readFile(join(directory, "status.txt"), "utf8"), /^fake\tready\t3\t1\t0\t/);
await writeFile(join(directory, "settings.txt"), "fake\t1\t1\n");
await manager.sync(true);
assert.equal(manager.needsApproval("mcp__fake__echo"), false);
await writeFile(join(directory, "settings.txt"), "fake\t0\t0\n");
await manager.sync(true);
assert.deepEqual(manager.toolDefs(), []);
assert.match(await readFile(join(directory, "status.txt"), "utf8"), /^fake\toff\t0\t0\t0/);
await writeFile(join(directory, "settings.txt"), "");
await manager.sync(false); // master off
assert.deepEqual(manager.toolDefs(), []);
await manager.sync(true);
await manager.settle(10000);
assert.equal(manager.toolDefs().length, 3);

// A server that does not exist fails cleanly.
const missing = await manager.handleManagement("add_mcp_server", { name: "missing", command: "no-such-program-xyz" }, approve);
assert.equal(missing.state, "failed");

// Removing.
assert.equal((await manager.handleManagement("remove_mcp_server", { name: "missing" }, decline)).approved, false);
assert.equal(prompted.title, "Remove the \u201cmissing\u201d server?");
assert.equal((await manager.handleManagement("remove_mcp_server", { name: "missing" }, approve)).removed, "missing");
assert.equal((await manager.handleManagement("remove_mcp_server", { name: "fake" }, approve)).removed, "fake");
assert.deepEqual(manager.toolDefs(), []);
assert.deepEqual(JSON.parse(await readFile(configPath, "utf8")), { mcpServers: {} });

// A server gets the PC's environment, but none of the app's own keys, unless mcp.json gives it one.
const saved = join(directory, "environment.json");
const ours = ["DEEPSEEK_API_KEY", "Fish_Api_Key", "TAVILY_API_KEY", "BRAVE_SEARCH_API_KEY", "EXA_API_KEY", "WAIFU_REMOTE_VIEW", "WAIFU_ACCOUNT_TOKEN"];
for (const name of ours) process.env[name] = "private-value";
process.env.SOMETHING_ELSE = "kept";
await writeFile(configPath, JSON.stringify({ mcpServers: { fake: { ...args, env: { SAVE_ENVIRONMENT: saved, TAVILY_API_KEY: "its-own" } } } }));
await manager.sync(true);
await manager.settle(10000);
const received = JSON.parse(await readFile(saved, "utf8"));
assert.ok(!JSON.stringify(received).includes("private-value"));
assert.equal(received.TAVILY_API_KEY, "its-own");
assert.equal(received.SOMETHING_ELSE, "kept");
assert.ok(Object.keys(received).some(name => name.toUpperCase() === "PATH"));

// A broken config is reported, not overwritten.
await writeFile(configPath, "{ not json");
assert.match((await manager.handleManagement("add_mcp_server", args, approve)).error, /not valid JSON/);
assert.equal(await readFile(configPath, "utf8"), "{ not json");

await manager.close();
console.log("mcp client ok");
process.exit(0);
