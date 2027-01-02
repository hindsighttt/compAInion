// A small MCP (Model Context Protocol) client for her. It starts the stdio servers listed in mcp.json,
// shows their tools to DeepSeek as ordinary function tools, and routes her calls back to them.
// No dependencies: stdio MCP is newline-delimited JSON-RPC 2.0.
import { spawn } from "node:child_process";
import { createHash } from "node:crypto";
import { existsSync } from "node:fs";
import { readFile } from "node:fs/promises";
import { homedir } from "node:os";
import { delimiter, extname, join, isAbsolute } from "node:path";
import { createInterface } from "node:readline";
import { defaultCharacter, writeAtomic } from "./shared_files.mjs";

const protocolVersion = "2025-06-18";
const startTimeoutMs = 45000;
const callTimeoutMs = 90000;
const resultLimit = 12000;
const maxExposedTools = 40;
const serverNamePattern = /^[A-Za-z0-9][A-Za-z0-9_-]{0,31}$/;

// ---------- Launching ----------

// On Windows, npx, uvx and friends are .cmd files that Node cannot start directly.
function resolveLaunch(command, args) {
    if (process.platform !== "win32") return { file: command, args, options: {} };
    const hasDirectory = /[\\/]/.test(command);
    const extensions = extname(command) ? [""] : (process.env.PATHEXT || ".COM;.EXE;.BAT;.CMD").split(";");
    const directories = hasDirectory ? [""] : (process.env.PATH || "").split(delimiter);
    let found = command;
    search: for (const directory of directories) {
        for (const extension of extensions) {
            const candidate = hasDirectory ? command + extension : join(directory, command + extension);
            if (existsSync(candidate)) {
                found = candidate;
                break search;
            }
        }
    }
    if (!/\.(cmd|bat)$/i.test(found)) return { file: found, args, options: {} };
    // cmd.exe re-parses the line, so anything it treats as an operator is refused rather than escaped.
    for (const part of [found, ...args]) {
        if (/["%&|<>^\r\n]/.test(part)) throw new Error("This command uses characters that cmd.exe would reinterpret");
    }
    const quote = part => (/[\s()]/.test(part) ? `"${part}"` : part);
    return {
        file: process.env.ComSpec || "cmd.exe",
        args: ["/d", "/s", "/c", `"${[found, ...args].map(quote).join(" ")}"`],
        options: { windowsVerbatimArguments: true },
    };
}

// What a server may see of this process's environment: not the app's API keys, nor anything else of its own.
function sharedEnvironment() {
    const ours = /^(DEEPSEEK|FISH|TAVILY|BRAVE_SEARCH|EXA)_API_KEY$|^WAIFU_/i;
    const shared = Object.fromEntries(Object.entries(process.env).filter(([name]) => !ours.test(name)));
    // An app opened from Finder only gets the system's folders, and npx and uvx are not in those.
    if (process.platform === "darwin")
        shared.PATH = [...new Set([...(shared.PATH || "").split(delimiter).filter(Boolean), join(homedir(), ".local/bin"),
            "/opt/homebrew/bin", "/opt/homebrew/sbin", "/usr/local/bin"])].join(delimiter);
    return shared;
}

function publicToolName(server, tool) {
    const clean = text => text.replace(/[^A-Za-z0-9_-]/g, "_");
    const name = `mcp__${clean(server)}__${clean(tool)}`;
    if (name.length <= 64) return name;
    return `${name.slice(0, 55)}_${createHash("sha1").update(name).digest("hex").slice(0, 8)}`;
}

function renderResult(result) {
    const parts = [];
    for (const item of Array.isArray(result?.content) ? result.content : []) {
        if (item?.type === "text" && typeof item.text === "string") parts.push(item.text);
        else if (item?.type === "image" || item?.type === "audio") parts.push(`[${item.type} omitted]`);
        else if (item?.type === "resource") parts.push(item.resource?.text ?? `[resource ${item.resource?.uri ?? ""}]`);
        else if (item?.type === "resource_link") parts.push(`[link ${item.uri ?? ""}]`);
    }
    if (!parts.length && result?.structuredContent !== undefined) parts.push(JSON.stringify(result.structuredContent));
    let text = parts.join("\n");
    if (text.length > resultLimit) text = `${text.slice(0, resultLimit)}\n[truncated]`;
    return result?.isError ? { error: text || "The tool reported an error" } : { result: text || "(no output)" };
}

// ---------- One server ----------

class McpServer {
    constructor(name, definition) {
        this.name = name;
        this.definition = definition;
        this.state = "starting";
        this.message = "";
        this.tools = [];
        this.nextId = 1;
        this.pending = new Map();
        this.stderrTail = "";
        this.child = null;
        this.stopped = false;
    }

    async start() {
        try {
            const { file, args, options } = resolveLaunch(this.definition.command, this.definition.args ?? []);
            this.child = spawn(file, args, {
                ...options, stdio: ["pipe", "pipe", "pipe"], windowsHide: true,
                env: { ...sharedEnvironment(), ...(this.definition.env ?? {}) },
            });
        } catch (error) {
            return this.fail(error.message);
        }
        const child = this.child;
        child.on("error", error => this.fail(error.code === "ENOENT" ? `Could not find "${this.definition.command}"` : error.message));
        child.on("exit", code => {
            if (!this.stopped && this.state !== "failed") this.fail(this.stderrTail.trim().split(/\r?\n/).pop() || `The server exited (${code})`);
            this.rejectPending(new Error("The MCP server stopped"));
        });
        child.stdin.on("error", () => {});
        child.stderr.setEncoding("utf8").on("data", chunk => { this.stderrTail = (this.stderrTail + chunk).slice(-1500); });
        createInterface({ input: child.stdout, crlfDelay: Infinity }).on("line", line => this.receive(line));
        try {
            await this.request("initialize", {
                protocolVersion, capabilities: {}, clientInfo: { name: "waifuai", version: "1.0" },
            }, startTimeoutMs);
            this.notify("notifications/initialized");
            await this.refreshTools();
            if (this.state === "starting") this.state = "ready";
        } catch (error) {
            this.fail(error.message);
        }
    }

    fail(message) {
        if (this.stopped) return;
        this.state = "failed";
        this.message = String(message).replace(/\s+/g, " ").slice(0, 160);
        this.tools = [];
        this.onChange?.();
        this.child?.kill();
    }

    rejectPending(error) {
        for (const { reject, timer } of this.pending.values()) {
            clearTimeout(timer);
            reject(error);
        }
        this.pending.clear();
    }

    send(message) {
        if (!this.child || this.child.stdin.destroyed) throw new Error("The MCP server is not running");
        this.child.stdin.write(JSON.stringify(message) + "\n");
    }

    notify(method, params) {
        try {
            this.send({ jsonrpc: "2.0", method, ...(params ? { params } : {}) });
        } catch {
            // The server is gone; its exit handler reports that.
        }
    }

    request(method, params, timeoutMs = callTimeoutMs, signal) {
        return new Promise((resolve, reject) => {
            const id = this.nextId++;
            const timer = setTimeout(() => {
                this.pending.delete(id);
                this.notify("notifications/cancelled", { requestId: id, reason: "Timed out" });
                reject(new Error(`${method} timed out`));
            }, timeoutMs);
            const onAbort = () => {
                if (!this.pending.delete(id)) return;
                clearTimeout(timer);
                this.notify("notifications/cancelled", { requestId: id, reason: "Cancelled" });
                reject(new Error("Cancelled"));
            };
            signal?.addEventListener("abort", onAbort, { once: true });
            this.pending.set(id, {
                timer,
                resolve: value => { signal?.removeEventListener("abort", onAbort); resolve(value); },
                reject: error => { signal?.removeEventListener("abort", onAbort); reject(error); },
            });
            try {
                this.send({ jsonrpc: "2.0", id, method, ...(params ? { params } : {}) });
            } catch (error) {
                clearTimeout(timer);
                this.pending.delete(id);
                reject(error);
            }
        });
    }

    receive(line) {
        let message;
        try {
            message = JSON.parse(line);
        } catch {
            return; // Not JSON: some servers print banners on stdout.
        }
        if (message?.id !== undefined && (message.result !== undefined || message.error) && this.pending.has(message.id)) {
            const { resolve, reject, timer } = this.pending.get(message.id);
            this.pending.delete(message.id);
            clearTimeout(timer);
            if (message.error) reject(new Error(message.error.message || "The MCP server returned an error"));
            else resolve(message.result);
        } else if (message?.method && message.id !== undefined) {
            // A request from the server. Only ping is supported; roots, sampling and elicitation are not offered.
            if (message.method === "ping") this.send({ jsonrpc: "2.0", id: message.id, result: {} });
            else this.send({ jsonrpc: "2.0", id: message.id, error: { code: -32601, message: "Not supported" } });
        } else if (message?.method === "notifications/tools/list_changed") {
            this.refreshTools().then(() => this.onChange?.()).catch(() => {});
        }
    }

    async refreshTools() {
        const tools = [];
        let cursor;
        do {
            const page = await this.request("tools/list", cursor ? { cursor } : {}, 20000);
            for (const tool of page?.tools ?? []) if (typeof tool?.name === "string" && tool.name) tools.push(tool);
            cursor = page?.nextCursor;
        } while (cursor && tools.length < 200);
        this.tools = tools;
    }

    async call(tool, args, signal) {
        const result = await this.request("tools/call", { name: tool, arguments: args ?? {} }, callTimeoutMs, signal);
        return renderResult(result);
    }

    close() {
        this.stopped = true;
        this.rejectPending(new Error("The MCP server stopped"));
        try {
            this.child?.stdin.end();
        } catch {
            // Already closed.
        }
        const child = this.child;
        if (child) setTimeout(() => {
            child.kill();
            // A program the server started can still hold these, and an open pipe keeps this process running.
            child.stdout?.destroy();
            child.stderr?.destroy();
        }, 400).unref();
    }
}

// ---------- Her own management tools ----------

const text = { type: "string" };
export const mcpManagementTools = [
    { type: "function", function: {
        name: "list_mcp_servers",
        description: "List the MCP servers in your config with their state and how many tools each offers.",
        parameters: { type: "object", properties: {}, required: [], additionalProperties: false },
    } },
    { type: "function", function: {
        name: "add_mcp_server",
        description: "Add an MCP server to your own config when the user asks you to. The user is asked to approve it, "
            + "and it starts right away. Only stdio servers started by a command are supported, for example "
            + "command \"npx\" with args [\"-y\", \"@modelcontextprotocol/server-filesystem\", \"C:\\\\folder\"].",
        parameters: { type: "object", properties: {
            name: { ...text, description: "Short id: letters, digits, dash or underscore, at most 32." },
            command: { ...text, description: "The program to run, such as npx, uvx, node or python." },
            args: { type: "array", items: text, description: "Arguments for the command." },
            env: { type: "object", additionalProperties: text, description: "Environment variables the server needs, such as API keys the user gave you." },
        }, required: ["name", "command"], additionalProperties: false },
    } },
    { type: "function", function: {
        name: "remove_mcp_server",
        description: "Remove an MCP server from your config when the user asks you to. The user is asked to approve it.",
        parameters: { type: "object", properties: { name: text }, required: ["name"], additionalProperties: false },
    } },
];

// ---------- The manager ----------

const clean = value => String(value ?? "").replace(/[\t\r\n]+/g, " ").slice(0, 160);

export class McpManager {
    // configPath: mcp.json. settingsPath: per-server overrides Studio writes. statusPath: what Studio shows.
    constructor({ configPath, settingsPath, statusPath }) {
        this.configPath = configPath;
        this.settingsPath = settingsPath;
        this.statusPath = statusPath;
        this.servers = new Map();
        this.settings = new Map();
        this.toolMap = new Map();
        this.lastStatus = "";
        this.configError = "";
        this.closed = false;
    }

    async readConfig() {
        let raw;
        try {
            raw = await readFile(this.configPath, "utf8");
        } catch (error) {
            if (error.code === "ENOENT") return { servers: {}, document: { mcpServers: {} } };
            throw error;
        }
        let document;
        try {
            document = JSON.parse(raw.replace(/^\uFEFF/, ""));
        } catch {
            throw new Error("mcp.json is not valid JSON");
        }
        const servers = document?.mcpServers;
        if (!servers || typeof servers !== "object" || Array.isArray(servers)) {
            if (document && typeof document === "object" && !Array.isArray(document) && !("mcpServers" in document)) {
                document.mcpServers = {};
                return { servers: {}, document };
            }
            throw new Error("mcp.json needs an mcpServers object");
        }
        return { servers, document };
    }

    async readSettings() {
        this.settings = new Map();
        try {
            for (const line of (await readFile(this.settingsPath, "utf8")).split(/\r?\n/)) {
                const [name, enabled, auto] = line.split("\t");
                if (name) this.settings.set(name, { enabled: enabled !== "0", auto: auto === "1" });
            }
        } catch {
            // No overrides yet: everything is on and asks before each call.
        }
    }

    setting(name) {
        return this.settings.get(name) ?? { enabled: true, auto: false };
    }

    // Brings the running servers in line with mcp.json and the Studio switches. master is the "Let her use
    // MCP servers" setting: with it off, nothing runs.
    async sync(master) {
        this.master = master;
        let servers = {};
        this.configError = "";
        try {
            servers = (await this.readConfig()).servers;
        } catch (error) {
            this.configError = error.message;
        }
        await this.readSettings();
        if (this.closed) return; // Closed while the files were read: a server started now would never be stopped.
        const wanted = new Map();
        if (master) {
            for (const [name, definition] of Object.entries(servers)) {
                if (this.setting(name).enabled) wanted.set(name, definition);
            }
        }
        for (const [name, server] of [...this.servers]) {
            const definition = wanted.get(name);
            if (!definition || JSON.stringify(definition) !== JSON.stringify(server.definition)) {
                server.close();
                this.servers.delete(name);
            }
        }
        for (const [name, definition] of wanted) {
            if (this.servers.has(name)) continue;
            const server = new McpServer(name, definition);
            if (!serverNamePattern.test(name) || typeof definition?.command !== "string" || !definition.command) {
                server.state = "failed";
                server.message = typeof definition?.url === "string"
                    ? "Remote servers are not supported yet" : "Needs a name of letters and digits and a command";
            } else {
                server.onChange = () => this.publish(servers);
                server.start().then(() => this.publish(servers));
            }
            this.servers.set(name, server);
        }
        this.rebuildTools();
        await this.publish(servers, master);
    }

    rebuildTools() {
        this.toolMap = new Map();
        for (const server of this.servers.values()) {
            if (server.state !== "ready") continue;
            for (const tool of server.tools) {
                if (this.toolMap.size >= maxExposedTools) return;
                this.toolMap.set(publicToolName(server.name, tool.name), { server, tool });
            }
        }
    }

    toolDefs() {
        this.rebuildTools();
        return [...this.toolMap].map(([name, { server, tool }]) => {
            const schema = tool.inputSchema && typeof tool.inputSchema === "object" ? { ...tool.inputSchema } : {};
            delete schema.$schema;
            if (schema.type !== "object") schema.type = "object";
            if (!schema.properties) schema.properties = {};
            const description = `[MCP: ${server.name}] ${tool.description ?? tool.title ?? tool.name}`.slice(0, 700);
            return { type: "function", function: { name, description, parameters: schema } };
        });
    }

    owns(name) {
        return this.toolMap.has(name);
    }

    describeCall(name, args) {
        const { server, tool } = this.toolMap.get(name);
        let shown = JSON.stringify(args ?? {}, null, 1);
        if (shown.length > 900) shown = `${shown.slice(0, 900)}\n[more]`;
        return `${defaultCharacter.name} wants to use "${tool.name}" from the MCP server "${server.name}".\n\nArguments:\n${shown}`;
    }

    // The same question for the app's own prompt, which has room for everything.
    promptCall(name, args) {
        const { server, tool } = this.toolMap.get(name);
        let room = 20000;
        const values = Object.entries(args && typeof args === "object" ? args : {}).map(([key, value]) => {
            const text = typeof value === "string" ? value : JSON.stringify(value) ?? "";
            const shown = text.slice(0, room);
            room -= shown.length;
            return [key, shown.length < text.length ? `${shown}\n[${text.length - shown.length} more characters]` : shown];
        });
        return { title: `Use \u201c${tool.name}\u201d from ${server.name}?`, allow: "Use tool", ...(values.length ? { block: ["values", values] } : {}) };
    }

    needsApproval(name) {
        return !this.setting(this.toolMap.get(name).server.name).auto;
    }

    async call(name, args, signal) {
        const entry = this.toolMap.get(name);
        if (!entry) return { error: "That MCP tool is not available" };
        if (entry.server.state !== "ready") return { error: `The ${entry.server.name} server is not running` };
        try {
            return await entry.server.call(entry.tool.name, args && typeof args === "object" ? args : {}, signal);
        } catch (error) {
            return { error: error.message };
        }
    }

    list() {
        return [...this.servers.values()].map(server => ({
            name: server.name, state: server.state, tools: server.tools.length, message: server.message,
        }));
    }

    async publish(servers, master) {
        try {
            if (master === undefined) master = this.servers.size > 0 || this.lastMaster;
            this.lastMaster = master;
            const rows = [];
            for (const [name, definition] of Object.entries(servers ?? {})) {
                const running = this.servers.get(name);
                const setting = this.setting(name);
                const state = !master || !setting.enabled ? "off" : (running?.state ?? "starting");
                const message = state === "off" ? "" : (running?.message ?? (typeof definition?.url === "string" ? "Remote servers are not supported yet" : ""));
                rows.push([name, state, running?.tools.length ?? 0, setting.enabled ? 1 : 0, setting.auto ? 1 : 0, message].map(clean).join("\t"));
            }
            if (this.configError) rows.unshift(["!config", "failed", 0, 1, 0, this.configError].map(clean).join("\t"));
            const body = rows.join("\n") + (rows.length ? "\n" : "");
            if (body === this.lastStatus) return;
            this.lastStatus = body;
            await writeAtomic(this.statusPath, body);
        } catch {
            // Status is informational only.
        }
    }

    // ----- Her config tools -----

    async handleManagement(name, args, ask) {
        if (name === "list_mcp_servers") {
            const { servers } = await this.readConfig().catch(() => ({ servers: {} }));
            return { servers: Object.keys(servers).map(server => {
                const running = this.servers.get(server);
                return { name: server, state: running?.state ?? "off", tools: running?.tools.length ?? 0, message: running?.message ?? "" };
            }) };
        }
        if (name === "add_mcp_server") return this.addServer(args, ask);
        if (name === "remove_mcp_server") return this.removeServer(args, ask);
        return { error: "Unknown MCP tool" };
    }

    async addServer(args, ask) {
        const { name, command } = args ?? {};
        const list = Array.isArray(args?.args) ? args.args : [];
        const env = args?.env && typeof args.env === "object" && !Array.isArray(args.env) ? args.env : {};
        if (typeof name !== "string" || !serverNamePattern.test(name)) return { error: "Use a short name of letters, digits, dash or underscore" };
        if (typeof command !== "string" || !command.trim() || command.length > 260 || /[\r\n\0]/.test(command)) return { error: "Supply the command to run" };
        if (list.length > 32 || list.some(item => typeof item !== "string" || item.length > 500 || /[\r\n\0]/.test(item))) return { error: "The arguments must be up to 32 short strings" };
        const envEntries = Object.entries(env);
        if (envEntries.length > 16 || envEntries.some(([key, value]) => !/^[A-Za-z_][A-Za-z0-9_]*$/.test(key) || typeof value !== "string" || value.length > 2000)) {
            return { error: "The environment must be up to 16 NAME: value strings" };
        }
        try {
            resolveLaunch(command.trim(), list);
        } catch (error) {
            return { error: error.message };
        }
        let config;
        try {
            config = await this.readConfig();
        } catch (error) {
            return { error: `${error.message}. Ask the user to fix it before adding servers.` };
        }
        if (name in config.servers) return { error: `A server named ${name} already exists` };
        const summary = `${defaultCharacter.name} wants to add an MCP server named "${name}". It will run this program on your PC:\n\n`
            + `${[command.trim(), ...list].join(" ")}\n\n`
            + (envEntries.length ? `With environment variables: ${envEntries.map(([key]) => key).join(", ")}\n\n` : "")
            + "Only approve servers you trust. They can read and change what their tools can reach.";
        const prompt = {
            title: `Add the \u201c${name}\u201d server?`, allow: "Add server", block: ["code", [command.trim(), ...list].join(" ")],
            ...(envEntries.length ? { facts: [["Is given", envEntries.map(([key]) => key).join(", ")]] } : {}),
            caution: "This program runs on your PC. Only add servers you trust.",
        };
        if (!(await ask(summary, prompt))) return { error: "The user declined adding this server", approved: false };
        const definition = { command: command.trim(), args: list, ...(envEntries.length ? { env } : {}) };
        config.document.mcpServers = { ...config.servers, [name]: definition };
        await writeAtomic(this.configPath, JSON.stringify(config.document, null, 2) + "\n");
        await this.sync(this.master === true);
        if (this.master !== true) {
            return { added: name, approved: true, note: "Saved, but MCP servers are switched off in Studio, so it is not running yet. Ask the user to turn on Companion capabilities > MCP servers." };
        }
        const server = this.servers.get(name);
        // Give the new server a moment to report its tools so she can say what she got.
        for (let waited = 0; server?.state === "starting" && waited < 20000; waited += 200) await new Promise(done => setTimeout(done, 200));
        this.rebuildTools();
        return server?.state === "ready"
            ? { added: name, tools: server.tools.map(tool => tool.name).slice(0, 30), approved: true }
            : { added: name, state: server?.state ?? "failed", error: server?.message || "It did not finish starting. Check the command.", approved: true };
    }

    async removeServer(args, ask) {
        const name = args?.name;
        if (typeof name !== "string") return { error: "Supply the server name" };
        let config;
        try {
            config = await this.readConfig();
        } catch (error) {
            return { error: error.message };
        }
        if (!(name in config.servers)) return { error: `No server named ${name}` };
        if (!(await ask(`${defaultCharacter.name} wants to remove the MCP server "${name}" from her config.`,
            { title: `Remove the \u201c${name}\u201d server?`, allow: "Remove server" }))) {
            return { error: "The user declined removing this server", approved: false };
        }
        const { [name]: removed, ...rest } = config.servers;
        config.document.mcpServers = rest;
        await writeAtomic(this.configPath, JSON.stringify(config.document, null, 2) + "\n");
        await this.sync(this.master === true);
        return { removed: name, approved: true };
    }

    // For process exit, where timers no longer run.
    killAll() {
        for (const server of this.servers.values()) {
            server.stopped = true;
            try {
                server.child?.kill();
            } catch {
                // Already gone.
            }
        }
    }

    // Waits until servers that are still starting have reported their tools (or the time runs out).
    async settle(timeoutMs) {
        for (let waited = 0; waited < timeoutMs && [...this.servers.values()].some(server => server.state === "starting"); waited += 100) {
            await new Promise(done => setTimeout(done, 100));
        }
        this.rebuildTools();
    }

    async close() {
        this.closed = true;
        for (const server of this.servers.values()) server.close();
        this.servers.clear();
        this.toolMap = new Map();
    }
}

export function defaultMcpConfigPath() {
    if (process.env.WAIFU_MCP_CONFIG) return process.env.WAIFU_MCP_CONFIG;
    const base = process.env.LOCALAPPDATA || (process.platform === "darwin" ? join(homedir(), "Library", "Application Support")
        : join(process.env.HOME || ".", ".waifuai"));
    return join(isAbsolute(base) ? base : join(".", base), "WaifuAI", "mcp.json");
}
