(() => {
    "use strict";

    if (!["zzz-studio.app", "zzz.0b05.com"].includes(location.hostname)) {
        throw new Error("Run this snippet in the ZZZ Studio tab where you saved your poses.");
    }

    const savedPoses = JSON.parse(localStorage.getItem("zzz-studio.saved-poses.v1") ?? "{}");
    const frames = [];
    const usedTimes = new Set();
    for (const entry of savedPoses.cissia ?? []) {
        const match = /^Tail @ (\d+(?:\.\d+)?)$/i.exec(entry.name?.trim() ?? "");
        if (!match) continue;
        const time = Number(match[1]);
        if (!Number.isFinite(time) || usedTimes.has(time)) {
            throw new Error(`Invalid or duplicate tail keyframe time in "${entry.name}".`);
        }
        usedTimes.add(time);
        const snapshot = entry.data?.snapshot;
        if (!snapshot || !["rest", "additive"].includes(snapshot.mode)) {
            throw new Error(`"${entry.name}" has no readable pose snapshot.`);
        }
        const angles = (snapshot.extraBoneAngles ?? []).filter(([name]) => /^Skn_Tail_(?:0?[1-9]|1[0-3])$/i.test(name));
        const extraBoneAngles = angles.map(([name, rotation]) => {
            const values = [rotation.bend, rotation.swing, rotation.twist];
            if (values.some(value => !Number.isFinite(value) || Math.abs(value) > 180)) {
                throw new Error(`Invalid angles for ${name} in "${entry.name}".`);
            }
            const number = Number(name.slice(name.lastIndexOf("_") + 1));
            return [`Skn_Tail_${String(number).padStart(2, "0")}`,
                { bend: values[0], swing: values[1], twist: values[2] }];
        });
        if (new Set(extraBoneAngles.map(([name]) => name)).size !== extraBoneAngles.length) {
            throw new Error(`"${entry.name}" contains duplicate tail controls.`);
        }
        frames.push({ time, extraBoneAngles });
    }
    if (!frames.some(frame => frame.extraBoneAngles.length > 0)) {
        throw new Error('Save at least one edited Cissia tail pose under My poses, named e.g. "Tail @ 0.5".');
    }
    frames.sort((a, b) => a.time - b.time);

    const picker = document.createElement("input");
    picker.type = "file";
    picker.accept = ".json,application/json";
    picker.addEventListener("change", async () => {
        try {
            const file = picker.files[0];
            if (!file) return;
            const project = JSON.parse(await file.text());
            if (project.version !== 1 || project.sourceCharacterId !== "cissia" ||
                !Array.isArray(project.keyframes) || !project.keyframes.length ||
                !Number.isFinite(project.duration) || project.duration <= 0) {
                throw new Error("Choose a Cissia Animation Maker project exported as JSON.");
            }
            if (frames.some(frame => frame.time > project.duration)) {
                throw new Error(`At least one Tail @ timestamp exceeds the clip duration (${project.duration}s).`);
            }
            if (project.waifuTailKeyframes) {
                throw new Error("Choose the Animation Maker export before the tail edits were merged.");
            }
            project.waifuTailKeyframes = frames;
            const url = URL.createObjectURL(new Blob([JSON.stringify(project, null, 2)], { type: "application/json" }));
            const download = document.createElement("a");
            download.href = url;
            download.download = file.name.replace(/\.json$/i, "") + "-tail.json";
            download.click();
            setTimeout(() => URL.revokeObjectURL(url), 1000);
            console.info(`Saved ${frames.length} tail keyframes in ${download.download}.`);
        } catch (error) {
            console.error(error.message);
        }
    }, { once: true });
    picker.click();
})();
