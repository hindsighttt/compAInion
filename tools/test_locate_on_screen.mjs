// node tools/test_locate_on_screen.mjs
import assert from "node:assert/strict";
import { test } from "node:test";
import { locateOnScreen } from "./desktop_agent.mjs";

const run = async (answers) => {
    const requests = [];
    const result = await locateOnScreen({ target: "the Save button" }, {
        invoke: async (name, args) => {
            requests.push([name, args]);
            return name === "capture_pointing_screen"
                ? { capture_id: "one", image_file: "whole.png", size: [1280, 540], window: null }
                : { image_file: "part.png", size: [960, 540], left: 45, top: 159, scale: 2 };
        },
        inspectImage: async () => JSON.stringify(answers.shift()),
        sendStatus() {},
        signal: new AbortController().signal,
    });
    return { result, requests };
};
const first = { status: "found", description: "On the left.", box: [245, 281, 326, 308] };

test("the closer look decides where the outline goes", async () => {
    // The first box is 41 pixels too high, as the vision model placed it on a 2560 x 1080 screen.
    const { result, requests } = await run([first, { status: "found", box: [399, 327, 561, 376] }]);
    assert.deepEqual(requests[1], ["zoom_pointing_screen", { capture_id: "one", box: first.box }]);
    assert.deepEqual(result, { status: "found", description: "On the left.", captureId: "one", box: [244, 322, 326, 347] });
});

test("nothing is outlined when the closer look does not find it", async () => {
    for (const closer of [{ status: "not_found" }, { status: "found", box: [0, 0, 961, 20] }, null]) {
        assert.equal((await run([first, closer])).result.status, "unavailable");
    }
});

test("no closer look when the target is ambiguous", async () => {
    const { result, requests } = await run([{ status: "ambiguous", description: "Two of them." }]);
    assert.deepEqual(result, { status: "ambiguous", description: "Two of them." });
    assert.equal(requests.length, 1);
});
