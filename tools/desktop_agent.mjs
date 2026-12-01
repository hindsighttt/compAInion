const text = { type: "string" };
const integer = { type: "integer" };

function tool(name, description, properties, required = []) {
    return { type: "function", function: {
        name, description, parameters: { type: "object", properties, required, additionalProperties: false },
    } };
}

export const desktopTools = [
    tool("list_files", "List the immediate children of a workspace directory. Paths are workspace-relative; absolute paths such as C:\\Users work only if the user turned on full disk access.", { path: text }),
    tool("find_files", "Find workspace files by glob pattern, for example **/*.py.", { pattern: text }, ["pattern"]),
    tool("search_files", "Search workspace text for a literal phrase, case-insensitive.", { query: text, path: text }, ["query"]),
    tool("read_file", "Read a range from a UTF-8 workspace file with line numbers.", { path: text, start: integer, lines: integer }, ["path"]),
    tool("edit_file", "Replace a unique exact string in an existing file after showing its diff for approval.", {
        path: text, old_text: text, new_text: text,
    }, ["path", "old_text", "new_text"]),
    tool("create_file", "Create a new UTF-8 file in the workspace after approval.", {
        path: text, content: text,
    }, ["path", "content"]),
    tool("run_command", "Run an approved PowerShell command. Use for builds, tests, Git and other terminal tasks.", {
        command: text, cwd: text, timeout_seconds: integer,
    }, ["command"]),
    tool("open_path", "Open an approved local workspace file or folder in its default Windows app.", { path: text }, ["path"]),
    tool("open_app", "Open an approved app: Notepad, Calculator, or File Explorer.", { app: text }, ["app"]),
    tool("update_plan", "Track progress on a longer task. Replace the current plan with short action items and their states.", {
        steps: { type: "array", items: { type: "object", properties: {
            task: text, state: { type: "string", enum: ["pending", "in_progress", "done"] },
        }, required: ["task", "state"], additionalProperties: false } },
    }, ["steps"]),
    tool("web_search", "Search the web for current or unfamiliar information. Returns titles, URLs and snippets.", {
        query: text, count: integer,
    }, ["query"]),
    tool("fetch_url", "Read a public web page as plain text, optionally continuing from next_offset.", {
        url: text, offset: integer,
    }, ["url"]),
    tool("list_coding_agents", "Check whether the installed Claude Code, Codex and OpenCode CLIs are available.", {}),
    tool("delegate_coding_task",
        "Launch a task on one coding CLI in the background. Returns immediately with a run ID; the report is delivered later, once, as a background notification. After launching, tell the user and end your turn: do not wait, poll, or guess at results before the notification arrives. Review is the default; work permits edits and commands after approval. Resume only with a finished run ID from this workspace, and only for real follow-up work, not to fetch a report again.",
        { agent: { type: "string", enum: ["claude", "codex", "opencode"] }, task: text,
          access: { type: "string", enum: ["review", "work"] }, cwd: text, resume_run_id: text,
          model: text, timeout_seconds: integer }, ["agent", "task"]),
    tool("list_agent_runs", "List recent delegated runs in the current workspace, with IDs, status (running, finishing, or finished), and whether they can resume. Use it when the user asks about past runs, not to check on a run you just launched.", {
        agent: { type: "string", enum: ["claude", "codex", "opencode"] },
    }),
    tool("read_agent_report", "Read a saved coding agent report, optionally continuing from next_offset. A run's report is unavailable until its background notification has been delivered; never use this to poll. Reports already delivered are for answering follow-up questions, not for announcing the run again.", {
        run_id: text, offset: integer,
    }, ["run_id"]),
];

const maxCalls = 32;

export async function runDesktopTurn(messages, complete, invoke, available = desktopTools) {
    let calls = 0;
    for (;;) {
        const tools = calls < maxCalls ? available : [];
        const message = await complete(messages, tools);
        const requested = message.tool_calls ?? [];
        if (!Array.isArray(requested)) throw new Error("DeepSeek returned invalid tool calls");
        if (!requested.length) {
            const reply = typeof message.content === "string" ? message.content.trim() : "";
            if (!reply) throw new Error("DeepSeek returned an empty reply");
            return reply;
        }
        if (!tools.length) return "I reached the tool limit for this request. Ask me to continue to take the next step.";
        if (requested.some(call => typeof call?.id !== "string" || !call.id || call.type !== "function"
            || typeof call.function?.name !== "string")) throw new Error("DeepSeek returned invalid tool calls");
        messages.push({ role: "assistant", content: message.content ?? null, tool_calls: requested });
        for (const call of requested) {
            let result;
            if (calls >= maxCalls) {
                result = { error: "Tool limit reached. Summarize progress without requesting more tools." };
            } else {
                calls++;
                let args;
                try {
                    args = JSON.parse(call.function.arguments);
                } catch {
                    result = { error: "Tool arguments must be a JSON object" };
                }
                if (!result) result = await invoke(call.function.name, args);
            }
            messages.push({ role: "tool", tool_call_id: call.id, content: JSON.stringify(result) });
        }
    }
}
