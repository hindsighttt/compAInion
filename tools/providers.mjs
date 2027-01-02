// The services that write her replies and speak them. Two versions behind the same functions: with the person's own
// keys for DeepSeek and Fish Audio, or through their compAInion account, where our server holds the keys and the plan
// has a limit. chat() returns a message in DeepSeek's form, speech() a stream of 16-bit mono PCM.

import { Readable } from "node:stream";
import { setTimeout as delay } from "node:timers/promises";
import { defaultCharacter } from "./shared_files.mjs";

export const speechSampleRate = 44100;
// Indexes are saved in controls.cfg; keep this order in sync with voice_controls.hpp and append new models.
const fishModels = ["s2.1-pro-free", "s2.1-pro", "drama-3", "s2-pro", "s1", "s3-pro", "s3-pro-free"];
// The ones a plan can have. The server knows the plan, and swaps a model it doesn't include for its own.
const accountModels = ["s3-pro-free", "s2.1-pro-free", "s3-pro", "s2.1-pro", "s2-pro"];
const fishQualities = ["normal", "balanced", "low"];

// How long the voice service may take to start answering.
const speechResponseTimeoutMs = 60000;
const chatTimeoutMs = 30000;
// The server gives up after 100 seconds. Giving up earlier here would charge the person for nothing.
const accountChatTimeoutMs = 110000;

const accountAddress = "https://ztqnusugdvlwrttfgdti.supabase.co/functions/v1/api";

/** What the account server refused. `problem` is its word for it; the message is for the person. */
export class AccountProblem extends Error {
    constructor(problem, message) {
        super(message);
        this.problem = problem;
    }
}

const dayOf = date => date.toLocaleDateString("en-US", { month: "long", day: "numeric" });
function timeOf(date) {
    const time = date.toLocaleTimeString([], { hour: "numeric", minute: "2-digit" });
    return date.toDateString() === new Date().toDateString() ? `at ${time}` : `on ${dayOf(date)} at ${time}`;
}

function explain(problem, retryAt, status) {
    const date = new Date(retryAt ?? NaN);
    const known = !Number.isNaN(date.getTime());
    switch (problem) {
    case "signed_out": return "This PC isn't connected to your compAInion account any more. Connect it again in Settings, then restart compAInion.";
    case "pc_taken": return "This PC already uses another Free account, and each PC can have one. Connect that one in Settings, then restart compAInion. Paid plans work on any PC.";
    case "unknown_pc": return "The Free plan only works with the app from compainion.cc. If this is that one, check your internet connection and restart compAInion, then try again in a minute.";
    case "usage_used_up": return `You've used everything your plan has for this month.${known ? ` It starts over on ${dayOf(date)}.` : ""} You can see the plans at compainion.cc.`;
    case "usage_paused": return `You've used a lot in a short time, so she needs a break.${known ? ` She can answer again ${timeOf(date)}.` : ""}`;
    case "voice_used_up": return `Her voice time is used up${known ? ` until ${dayOf(date)}` : ""}, so she answers in text.`;
    case "too_long": return "That was too much at once. Try a shorter request.";
    case "slow_down": return "Too many requests at once. Try again in a moment.";
    case "provider_down": return "She's having trouble answering right now. Try again in a moment.";
    default: return `The compAInion server couldn't answer (HTTP ${status}). Try again in a moment.`;
    }
}

function speechSettings(settings) {
    const speed = Number.isFinite(settings.fishSpeed) ? Math.max(0.5, Math.min(2.0, settings.fishSpeed)) : 1.0;
    const voice = typeof settings.fishVoiceReference === "string" && /^[a-f0-9]{32}$/i.test(settings.fishVoiceReference)
        ? settings.fishVoiceReference.toLowerCase() : defaultCharacter.voice;
    return { latency: fishQualities[settings.fishQuality] ?? fishQualities[0], speed, voice };
}

// Limits only what happens inside `ask`. Audio that is read after it may take as long as it needs.
async function answerInTime(limit, signal, message, ask) {
    const deadline = new AbortController();
    const timer = setTimeout(() => deadline.abort(new DOMException(message, "TimeoutError")), limit);
    try {
        return await ask(AbortSignal.any([signal, deadline.signal]));
    } finally {
        clearTimeout(timer);
    }
}

function messageIn(choice, maxTokens) {
    if (!choice?.message) throw new Error("DeepSeek returned an empty response");
    if (choice.finish_reason === "length") {
        console.error(`DeepSeek stopped at its ${maxTokens}-token limit, so this reply ends early`);
    }
    return choice.message;
}

export function ownKeys({ deepseekKey, fishKey }) {
    const voiceModel = settings => fishModels[settings.fishModel] ?? fishModels[0];
    return {
        voiceModel,

        async chat(messages, tools, signal, { image = false, json = false } = {}) {
            const maxTokens = image ? 500 : 4096;
            const response = await fetch("https://api.deepseek.com/chat/completions", {
                method: "POST",
                headers: { Authorization: `Bearer ${deepseekKey}`, "Content-Type": "application/json" },
                body: JSON.stringify({
                    model: "deepseek-flash",
                    thinking: { type: "disabled" },
                    messages,
                    max_tokens: maxTokens,
                    ...(json ? { response_format: { type: "json_object" } } : {}),
                    ...(tools.length ? { tools, tool_choice: "auto" } : {}),
                }),
                redirect: "error",
                signal: AbortSignal.any([signal, AbortSignal.timeout(chatTimeoutMs)]),
            });
            if (!response.ok) {
                await response.body?.cancel();
                const details = { 401: "check the DeepSeek API key", 402: "check the DeepSeek API balance",
                    429: "the DeepSeek API rate limit was reached" };
                throw new Error(`DeepSeek HTTP ${response.status}${details[response.status] ? `: ${details[response.status]}` : ""}`);
            }
            return messageIn((await response.json()).choices?.[0], maxTokens);
        },

        async speech(text, settings, signal) {
            const model = voiceModel(settings);
            const { latency, speed, voice } = speechSettings(settings);
            const response = await answerInTime(speechResponseTimeoutMs, signal, "Fish Audio did not answer in time", within =>
                fetch("https://api.fish.audio/v1/tts", {
                    method: "POST",
                    headers: { Authorization: `Bearer ${fishKey}`, "Content-Type": "application/json", model },
                    body: JSON.stringify({ text, reference_id: voice, format: "pcm", sample_rate: speechSampleRate, latency, prosody: { speed } }),
                    redirect: "error",
                    signal: within,
                }));
            if (!response.ok || !response.body) {
                await response.body?.cancel();
                if (response.status === 402) throw new Error(`Fish Audio requires Developer API credits for ${model} (HTTP 402)`);
                throw new Error(`Fish Audio did not return PCM audio for ${model} (HTTP ${response.status})`);
            }
            return Readable.fromWeb(response.body);
        },
    };
}

/** testPort sends everything to a server on this computer instead, for the tests. */
export function throughAccount({ token, testPort }) {
    const address = testPort ? `http://127.0.0.1:${Number(testPort)}/functions/v1/api` : accountAddress;
    const voiceModel = settings => accountModels.find(model => model === fishModels[settings.fishModel]) ?? "s3-pro";

    // Returns what `read` makes of a good answer.
    async function ask(path, body, signal, { limit, retryWhenDown = 0, read }) {
        for (let tries = 0; ; ++tries) {
            let refusal;
            try {
                const answer = await answerInTime(limit, signal, "The compAInion server did not answer in time", async within => {
                    const response = await fetch(address + path, {
                        method: "POST",
                        headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" },
                        body: JSON.stringify(body),
                        redirect: "error", // The token must not follow one to somewhere else.
                        signal: within,
                    });
                    if (response.ok) return { good: await read(response) };
                    return { status: response.status, said: await response.json().catch(() => null) };
                });
                if ("good" in answer) return answer.good;
                refusal = answer;
            } catch (error) {
                signal.throwIfAborted();
                console.error(`The compAInion server could not be reached: ${error.cause?.code ?? error.name}`);
                throw new AccountProblem("offline", "Can't reach the compAInion server. Check your internet connection, then try again.");
            }
            // Another refusal, such as a hotel's sign-in page, isn't about the account.
            const problem = typeof refusal.said?.error === "string" ? refusal.said.error : "unknown";
            // Her last sentence may still be finishing on the server when the next one starts.
            if ((problem === "slow_down" && tries < 3) || (problem === "provider_down" && tries < retryWhenDown)) {
                await delay(1500, undefined, { signal });
                continue;
            }
            throw new AccountProblem(problem, explain(problem, refusal.said?.retry_at, refusal.status));
        }
    }

    return {
        voiceModel,

        async chat(messages, tools, signal, { image = false, json = false } = {}) {
            const answer = await ask("/chat", { messages, ...(tools.length ? { tools } : {}), ...(json ? { json } : {}) }, signal,
                { limit: accountChatTimeoutMs, read: response => response.json() });
            return messageIn(answer, image ? 500 : 4096);
        },

        async speech(text, settings, signal) {
            const { latency, speed, voice } = speechSettings(settings);
            return ask("/speech", { text, voice_id: voice, speed, latency, model: voiceModel(settings) }, signal,
                { limit: speechResponseTimeoutMs, retryWhenDown: 1, read: response => Readable.fromWeb(response.body) });
        },
    };
}
