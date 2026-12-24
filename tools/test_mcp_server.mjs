// A tiny stdio MCP server used by test_mcp_client.mjs.
import { writeFileSync } from "node:fs";
import { createInterface } from "node:readline";

if (process.env.SAVE_ENVIRONMENT) writeFileSync(process.env.SAVE_ENVIRONMENT, JSON.stringify(process.env));

const send = message => process.stdout.write(JSON.stringify(message) + "\n");
const tools = [
    { name: "echo", description: "Echo text back", inputSchema: { type: "object", properties: { text: { type: "string" } }, required: ["text"] } },
    { name: "add", description: "Add two numbers", inputSchema: { type: "object", properties: { a: { type: "number" }, b: { type: "number" } } } },
    { name: "fail", description: "Always fails", inputSchema: { type: "object", properties: {} } },
];

createInterface({ input: process.stdin }).on("line", line => {
    const message = JSON.parse(line);
    if (message.id === undefined) return;
    const reply = result => send({ jsonrpc: "2.0", id: message.id, result });
    if (message.method === "initialize") {
        console.log("banner text that is not JSON");
        reply({ protocolVersion: message.params.protocolVersion, capabilities: { tools: {} }, serverInfo: { name: "fake", version: "1" } });
    } else if (message.method === "tools/list") {
        reply({ tools });
    } else if (message.method === "tools/call") {
        const { name, arguments: args } = message.params;
        if (name === "echo") reply({ content: [{ type: "text", text: String(args.text) }] });
        else if (name === "add") reply({ content: [{ type: "text", text: String(args.a + args.b) }] });
        else reply({ isError: true, content: [{ type: "text", text: "nope" }] });
    } else {
        send({ jsonrpc: "2.0", id: message.id, error: { code: -32601, message: "unknown" } });
    }
});
