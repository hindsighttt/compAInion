// Her replies and voice through an account, with a server on this computer in the real one's place. For run_tests.py.
import assert from "node:assert/strict";
import { createServer } from "node:http";
import { afterEach, beforeEach, test } from "node:test";
import { AccountProblem, ownKeys, throughAccount } from "./providers.mjs";

const token = "cpd_secret";
let server, port, asked, answers, services, log;
const signal = new AbortController().signal;
const json = (status, body) => response => response.writeHead(status, { "Content-Type": "application/json" }).end(JSON.stringify(body));
const refuse = (status, error, retry_at) => json(status, { error, retry_at });
const said = message => json(200, { message, finish_reason: "stop" });

beforeEach(async () => {
    asked = [];
    log = [];
    console.error = (...words) => log.push(words.join(" "));
    server = createServer(async (request, response) => {
        const chunks = [];
        for await (const chunk of request) chunks.push(chunk);
        asked.push({ path: request.url, token: request.headers.authorization, body: JSON.parse(Buffer.concat(chunks)) });
        (answers.length > 1 ? answers.shift() : answers[0])(response);
    });
    await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
    port = server.address().port;
    services = throughAccount({ token, testPort: String(port) });
});
afterEach(() => {
    assert.ok(!log.join("\n").includes(token), "the token may never be logged");
    server.closeAllConnections();
    server.close();
});
const refused = async (promise, problem, words) => {
    const error = await promise.then(() => assert.fail("it should have been refused"), error => error);
    assert.ok(error instanceof AccountProblem, String(error));
    assert.equal(error.problem, problem);
    assert.match(error.message, words);
};
const read = async stream => Buffer.concat(await Array.fromAsync(stream));

test("a reply sends only what the server needs", async () => {
    const message = { role: "assistant", content: "Hi!" };
    answers = [said(message)];
    const tools = [{ type: "function", function: { name: "look" } }];
    assert.deepEqual(await services.chat([{ role: "user", content: "Hello" }], tools, signal), message);
    await services.chat([], [], signal, { image: true, json: true });
    assert.deepEqual(asked, [
        { path: "/functions/v1/api/chat", token: `Bearer ${token}`, body: { messages: [{ role: "user", content: "Hello" }], tools } },
        { path: "/functions/v1/api/chat", token: `Bearer ${token}`, body: { messages: [], json: true } }]);
});

test("her voice arrives as the server sends it", async () => {
    answers = [response => {
        response.writeHead(200, { "Content-Type": "audio/pcm" }).write(Buffer.from([1, 2]));
        setTimeout(() => response.end(Buffer.from([3, 4])), 50);
    }];
    const settings = { fishModel: 5, fishQuality: 2, fishSpeed: 9, fishVoiceReference: "A".repeat(32) };
    assert.deepEqual(await read(await services.speech("Hello", settings, signal)), Buffer.from([1, 2, 3, 4]));
    assert.deepEqual(asked[0].body, { text: "Hello", voice_id: "a".repeat(32), speed: 2, latency: "low", model: "s3-pro" });
});

test("models no plan has become one that it does", () => {
    const model = index => services.voiceModel({ fishModel: index });
    assert.deepEqual([0, 1, 2, 3, 4, 5, 6].map(model), ["s2.1-pro-free", "s2.1-pro", "s3-pro", "s2-pro", "s3-pro", "s3-pro", "s3-pro-free"]);
    assert.equal(ownKeys({}).voiceModel({ fishModel: 2 }), "drama-3", "with their own keys everything stays");
});

test("every limit says what happened and when it ends", async () => {
    const later = new Date(Date.now() + 40 * 86_400_000), day = later.toLocaleDateString("en-US", { month: "long", day: "numeric" });
    const cases = [
        [402, "usage_used_up", new RegExp(`this month\\. It starts over on ${day}\\.`)],
        [429, "usage_paused", new RegExp(`She can answer again on ${day} at `)],
        [402, "voice_used_up", new RegExp(`until ${day}, so she answers in text`)],
        [401, "signed_out", /Connect it again in Settings/],
        [409, "pc_taken", /already uses another Free account/],
        [409, "unknown_pc", /only works with the app from compainion\.cc/],
        [413, "too_long", /too much/],
        [503, "provider_down", /having trouble/],
    ];
    for (const [status, problem, words] of cases) {
        answers = [refuse(status, problem, later.toISOString())];
        await refused(services.chat([], [], signal), problem, words);
    }
    assert.equal(asked.length, cases.length, "none of these is worth asking twice");
    answers = [refuse(429, "usage_paused", "nonsense")];
    await refused(services.chat([], [], signal), "usage_paused", /break\.$/);
});

test("a busy server is asked again, a few times", async () => {
    answers = [refuse(429, "slow_down"), said({ role: "assistant", content: "Hi!" })];
    assert.equal((await services.chat([], [], signal)).content, "Hi!");
    answers = [refuse(503, "provider_down"), response => response.end(Buffer.from([1, 2]))];
    assert.equal((await read(await services.speech("Hello", {}, signal))).length, 2);
    assert.equal(asked.length, 4);
});

test("somebody else's answer isn't about the account", async () => {
    answers = [response => response.writeHead(401).end("<h1>Hotel Wi-Fi</h1>")];
    await refused(services.chat([], [], signal), "unknown", /HTTP 401/);
    // A redirect must not take the token along.
    answers = [response => response.writeHead(307, { Location: `http://127.0.0.1:${port}/elsewhere` }).end()];
    await refused(services.chat([], [], signal), "offline", /Can't reach/);
    assert.ok(!asked.some(request => request.path === "/elsewhere"));
    server.closeAllConnections();
    await new Promise(resolve => server.close(resolve));
    await refused(services.chat([], [], signal), "offline", /internet connection/);
});

test("talking over her stops the request at once", async () => {
    answers = [() => {}];
    const stop = new AbortController();
    const waiting = services.chat([], [], stop.signal);
    setTimeout(() => stop.abort(), 50);
    await assert.rejects(waiting, { name: "AbortError" });
});
