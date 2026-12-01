function exactRigPath(root, node) {
    const path = [];
    while (node !== root) {
        const parent = node.parent;
        if (!parent) return null;
        const index = parent.children.indexOf(node);
        if (index < 0) return null;
        path.push(index);
        node = parent;
    }
    return path.reverse();
}

function captureExactRig(root) {
    const nodes = [];
    root.traverse(node => {
        if (!node.isBone && !node.morphTargetInfluences?.length) return;
        const path = exactRigPath(root, node);
        if (!path?.length) return;
        const entry = { path, name: node.name ?? "" };
        if (node.isBone) {
            entry.position = node.position.toArray();
            entry.quaternion = node.quaternion.toArray();
            entry.scale = node.scale.toArray();
        }
        if (node.morphTargetInfluences?.length) {
            entry.weights = Array.from(node.morphTargetInfluences);
        }
        nodes.push(entry);
    });
    return { version: 1, nodes };
}

function normalizeExactRig(rig) {
    if (rig?.version !== 1 || !Array.isArray(rig.nodes) || !rig.nodes.length) return undefined;
    const vector = (value, length) => Array.isArray(value) && value.length === length && value.every(Number.isFinite);
    const paths = new Set();
    for (const node of rig.nodes) {
        if (!node || !Array.isArray(node.path) || !node.path.length ||
            !node.path.every(index => Number.isSafeInteger(index) && index >= 0) ||
            typeof node.name !== "string") return undefined;
        const id = node.path.join("/");
        if (paths.has(id)) return undefined;
        paths.add(id);
        if (node.position !== undefined || node.quaternion !== undefined || node.scale !== undefined) {
            if (!vector(node.position, 3) || !vector(node.quaternion, 4) || !vector(node.scale, 3) ||
                Math.hypot(...node.quaternion) < 1e-6) return undefined;
        } else if (!node.weights) return undefined;
        if (node.weights !== undefined && (!Array.isArray(node.weights) || !node.weights.every(Number.isFinite))) {
            return undefined;
        }
    }
    return rig;
}

function sameExactNode(a, b) {
    return b && a.name === b.name && a.path.length === b.path.length &&
        a.path.every((index, i) => index === b.path[i]) &&
        Boolean(a.quaternion) === Boolean(b.quaternion) && a.weights?.length === b.weights?.length;
}

function blendExactRig(a, b, weight, Quaternion) {
    if (!a || !b || a.nodes.length !== b.nodes.length ||
        !a.nodes.every((node, i) => sameExactNode(node, b.nodes[i]))) return undefined;
    const lerp = (x, y) => x.map((value, i) => value + (y[i] - value) * weight);
    return {
        version: 1,
        nodes: a.nodes.map((node, i) => {
            const other = b.nodes[i];
            const result = { path: node.path, name: node.name };
            if (node.quaternion) {
                result.position = lerp(node.position, other.position);
                result.scale = lerp(node.scale, other.scale);
                result.quaternion = new Quaternion().fromArray(node.quaternion).normalize()
                    .slerp(new Quaternion().fromArray(other.quaternion).normalize(), weight).toArray();
            }
            if (node.weights) result.weights = lerp(node.weights, other.weights);
            return result;
        }),
    };
}

function applyExactTracks(tracks, samples, times, root, bindingName, VectorTrack, QuaternionTrack, NumberTrack) {
    const frames = samples.map(pose => pose.exactRig?.nodes);
    const first = frames[0];
    if (!first || !frames.every(frame => frame?.length === first.length)) return;
    const replacements = new Map();
    const replace = (name, Track, values) => replacements.set(name, new Track(name, times, values));
    for (let i = 0; i < first.length; ++i) {
        const entry = first[i];
        if (!frames.every(frame => sameExactNode(entry, frame[i]))) continue;
        const node = entry.path.reduce((parent, index) => parent?.children[index], root);
        if (!node || node.name !== entry.name) continue;
        // Use the UUID for unambiguous binding, with the same fallback
        // as the maker so existing tracks for this node can be removed.
        const native = bindingName(node);
        if (!native) continue;
        const prefix = node.uuid || native;
        const add = (property, Track, values) => {
            const key = `${prefix}.${property}`;
            replace(key, Track, values);
            if (native !== prefix) replacements.set(`${native}.${property}`, null);
        };
        if (entry.quaternion && node.isBone) {
            const quaternions = [];
            let previous;
            for (const frame of frames) {
                let q = frame[i].quaternion;
                if (previous && previous.reduce((sum, value, j) => sum + value * q[j], 0) < 0) q = q.map(v => -v);
                quaternions.push(...q);
                previous = q;
            }
            add("position", VectorTrack, frames.flatMap(frame => frame[i].position));
            add("quaternion", QuaternionTrack, quaternions);
            add("scale", VectorTrack, frames.flatMap(frame => frame[i].scale));
        }
        if (entry.weights?.length === node.morphTargetInfluences?.length && entry.weights) {
            for (let j = 0; j < entry.weights.length; ++j) {
                add(`morphTargetInfluences[${j}]`, NumberTrack, frames.map(frame => frame[i].weights[j]));
            }
        }
    }
    if (!replacements.size) return;
    const remaining = tracks.filter(track => !replacements.has(track.name));
    tracks.length = 0;
    for (const track of remaining) tracks.push(track);
    for (const track of replacements.values()) if (track) tracks.push(track);
}

export { captureExactRig, normalizeExactRig, blendExactRig, applyExactTracks };
