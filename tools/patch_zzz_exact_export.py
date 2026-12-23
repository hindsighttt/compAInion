"""Create a local ZZZ Studio Exact-export override from the browser's JS file."""

import argparse
import re
from pathlib import Path
from urllib.request import Request, urlopen


SITE = "https://zzz-studio.app"
VIEWER_MODULE = re.compile(r"""["'](/_app/immutable/nodes/2\.[\w-]+\.js)["']""")
DEFAULT_OVERRIDES = Path(__file__).resolve().parents[1] / "build" / "zzz-chrome-overrides"


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError("This ZZZ Studio build differs from the inspected version. No override was written.")
    return source.replace(old, new, 1)


def legacy_changes(source):
    # The two supported builds rename their minified bindings but use the
    # same Maker exporter and animation drawer.
    builds = (
        ("Ei", "Cg", "Rn", "Bn", "Vn", "Mn", "vs", "_s"),
        ("Ai", "wg", "jn", "Un", "Rn", "In", "Es", "Ts"),
    )
    for sample, snapshot, quaternion, clip_class, vector_track, scalar_track, download, project in builds:
        if f"sampleGameClipPose:{sample},retargetMediaFrame:" in source:
            break
    else:
        raise ValueError("This ZZZ Studio build differs from the inspected versions. No override was written.")

    sample_pose = "let n=W?.getEditor();return!n||!M?null:M.withEvaluatedGameClip(e,t,"
    download_handler = f"function {download}(e){{if(p($).status!==`ready`)return;let t={project}(e,"
    create_clip = f"let S=r?`${{e.name}} [preview]`:e.name,C=new {clip_class}(S,a,p);"
    return (
        (
            "return{mode:`rest`,boneAngles:t,pelvisOffset:",
            "return{mode:`rest`,boneAngles:t,exactRig:normalizeExactRig(e.exactRig),pelvisOffset:",
        ),
        (
            "{mode:`rest`,boneAngles:s,pelvisOffset:d,lookAtDiamondPos:f,",
            f"{{mode:`rest`,boneAngles:s,exactRig:blendExactRig(e.exactRig,t.exactRig,r,{quaternion}),pelvisOffset:d,lookAtDiamondPos:f,",
        ),
        (
            f"function {sample}(e,t=0){{{sample_pose}()=>{snapshot}(n))}}",
            f"function {sample}(e,t=0,includeRig=false){{{sample_pose}()=>{{"
            f"const pose={snapshot}(n);if(includeRig)pose.exactRig=captureExactRig(n.root);return pose}})}}",
        ),
        (
            "mode:t,sampleAt:t=>C?.sampleGameClipPose(e,t)??null",
            "mode:t,sampleAt:seconds=>C?.sampleGameClipPose(e,seconds,t===`exact`)??null",
        ),
        (
            "s=i===`exact`?Math.max(1,Math.ceil(o/Math.max(1,a-1))):Math.max(1,Math.ceil(o/240))",
            "s=i===`exact`?1:Math.max(1,Math.ceil(o/240))",
        ),
        (
            "time:Hu(n,t,r),pose:{...Ru(i),mode:`rest`}",
            "time:e.mode===`exact`?Math.min(r,Math.round(n*1e4)/1e4):Hu(n,t,r),pose:{...Ru(i),mode:`rest`}",
        ),
        (
            "let n=Hu(e.time,t,r),i=Math.round(n*t);d.has(i)",
            "let n=i===`exact`?e.time:Hu(e.time,t,r),slot=i===`exact`?n:Math.round(n*t);d.has(slot)",
        ),
        (
            "d.set(i,{id:ju(`kf`),time:n,easing:`linear`,pose:e.pose})",
            "d.set(slot,{id:ju(`kf`),time:n,easing:`linear`,pose:e.pose})",
        ),
        (
            create_clip,
            f"applyExactTracks(p,s,o,t.root,g,{vector_track},Pn,{scalar_track});" + create_clip,
        ),
        (
            download_handler + "`editable`);",
            download_handler + "`exact`);",
        ),
        (
            "function du(e,t){",
            'const exactClipDownloadButton=X(`<button type="button" title="Download Exact animation JSON" '
            'aria-label="Download Exact animation JSON">JSON</button>`);function du(e,t){',
        ),
        (
            "var O=U(T,2);B(O,e=>{}),D(s)",
            "var O=U(T,2);B(O,show=>{if(!o()&&t.onExportClipJson)show(anchor=>{"
            "const button=exactClipDownloadButton();"
            "b(`click`,button,()=>t.onExportClipJson(n().clip.name));m(anchor,button)"
            "})}),D(s)",
        ),
    )


def cast_viewer_changes():
    return (
        (
            "return{mode:`rest`,boneAngles:t,...n.length>0?",
            "return{mode:`rest`,boneAngles:t,exactRig:normalizeExactRig(e.exactRig),...n.length>0?",
        ),
        (
            "return{mode:`rest`,boneAngles:s,...c.length>0?",
            "return{mode:`rest`,boneAngles:s,exactRig:blendExactRig(e.exactRig,t.exactRig,r,pr),...c.length>0?",
        ),
        (
            "function tl(e,t=0,n=Xe(),r=`in-place`){return $c(n,e,t,e=>Dj(e,{rootMotionMode:r,ignoreCurrentDetach:!0}))}",
            "function tl(e,t=0,n=Xe(),r=`in-place`,includeRig=false){return $c(n,e,t,editor=>{"
            "const frame=Dj(editor,{rootMotionMode:r,ignoreCurrentDetach:!0});"
            "if(includeRig)frame.pose.exactRig=captureExactRig(editor.root);return frame})}",
        ),
        (
            "mode:t,sampleAt:t=>S(A)?.sampleGameClipKeyframe(e,t,n,r)??null",
            "mode:t,sampleAt:seconds=>S(A)?.sampleGameClipKeyframe(e,seconds,n,r,t===`exact`)??null",
        ),
        (
            "s=i===`exact`?Math.max(1,Math.ceil(o/Math.max(1,a-1))):Math.max(1,Math.ceil(o/240))",
            "s=i===`exact`?1:Math.max(1,Math.ceil(o/240))",
        ),
        (
            "time:wv(n,t,r),pose:{...bv(e),mode:`rest`}",
            "time:e.exactRig?Math.min(r,Math.round(n*1e4)/1e4):wv(n,t,r),pose:{...bv(e),mode:`rest`}",
        ),
        (
            "let n=wv(e.time,t,r),i=Math.round(n*t);d.has(i)||d.set(i,",
            "let n=e.pose.exactRig?e.time:wv(e.time,t,r),slot=e.pose.exactRig?n:Math.round(n*t);d.has(slot)||d.set(slot,",
        ),
        (
            "time:wv(typeof t.time==`number`?t.time:0,r,i),easing:Cv(t.easing),pose:bv(t.pose)",
            "time:normalizeExactRig(t.pose.exactRig)?_v(t.time,0,i):wv(typeof t.time==`number`?t.time:0,r,i),"
            "easing:Cv(t.easing),pose:bv(t.pose)",
        ),
        (
            "for(let e of Ev(l))u.set(Math.round(e.time*r),e)",
            "for(let e of Ev(l))u.set(e.pose.exactRig?e.time:Math.round(e.time*r),e)",
        ),
        (
            "let N=r?`${e.name} [preview]`:e.name,ne=new Tr(N,o,_);",
            "applyExactTracks(_,c,s,t.root,S,mr,Er,Kn);let N=r?`${e.name} [preview]`:e.name,ne=new Tr(N,o,_);",
        ),
        (
            "function Ku(e){if(S(Q).status!==`ready`)return;let t=Gu(e,`editable`);",
            "function Ku(e){if(S(Q).status!==`ready`)return;let t=Gu(e,`exact`);",
        ),
        (
            "Zg=d(`<div><button type=\"button\"><span class=\"clip-row-bar\"",
            'exactClipDownloadButton=d(`<button type="button" title="Download Exact animation JSON" '
            'aria-label="Download Exact animation JSON">JSON</button>`),'
            "Zg=d(`<div><button type=\"button\"><span class=\"clip-row-bar\"",
        ),
        (
            "var N=H(ee,2);s(N,e=>{}),W(f)",
            "var N=H(ee,2);s(N,show=>{if(!d()&&t.onExportClipJson)show(anchor=>{"
            "const button=exactClipDownloadButton();"
            "i(`click`,button,()=>t.onExportClipJson(n().clip.name));_(anchor,button)"
            "})}),W(f)",
        ),
    )


def patch(source, helpers):
    if "sampleGameClipKeyframe:tl,retargetMediaFrame:" in source:
        changes = cast_viewer_changes()
    else:
        changes = legacy_changes(source)
    for old, new in changes:
        source = replace_once(source, old, new)
    # Keep the helper module importable by tests. Its private implementation
    # is embedded in the site module so the override stays a single file.
    helpers = helpers.removesuffix("export { captureExactRig, normalizeExactRig, blendExactRig, applyExactTracks };")
    return "// Local override for Viewer JSON download and Maker Exact export\n" + helpers + "\n" + source


def fetch_source(path):
    request = Request(SITE + path, headers={"User-Agent": "compAInion-ZZZ-Override/1.0"})
    with urlopen(request, timeout=30) as response:
        return response.read().decode("utf-8-sig")


def refresh_override(overrides, helpers):
    modules = set(VIEWER_MODULE.findall(fetch_source("/")))
    if len(modules) != 1:
        raise ValueError("Could not identify a unique ZZZ Studio viewer module. No override was written.")
    module = modules.pop()
    result = patch(fetch_source(module), helpers)
    output = overrides / "zzz-studio.app" / module.lstrip("/")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(result, encoding="utf-8")
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original", nargs="?", type=Path, help="the unchanged JS file served by ZZZ Studio")
    parser.add_argument("output", nargs="?", type=Path, help="the DevTools Local Overrides copy of that file")
    parser.add_argument(
        "--refresh", nargs="?", const=DEFAULT_OVERRIDES, type=Path, metavar="OVERRIDES_FOLDER",
        help="download and patch the current viewer module (default folder: build/zzz-chrome-overrides)",
    )
    args = parser.parse_args()
    if args.refresh is not None:
        if args.original is not None or args.output is not None:
            parser.error("--refresh cannot be used with original and output files.")
    elif args.original is None or args.output is None:
        parser.error("Pass --refresh or provide both original and output files.")
    try:
        helper_file = Path(__file__).with_name("zzz_exact_rig.mjs")
        helpers = helper_file.read_text(encoding="utf-8").rstrip()
        if args.refresh is not None:
            output = refresh_override(args.refresh, helpers)
        else:
            output = args.output
            if args.original.resolve() == output.resolve():
                raise ValueError("Use a separate Local Overrides file to preserve the original.")
            original = args.original.read_text(encoding="utf-8-sig")
            output.write_text(patch(original, helpers), encoding="utf-8")
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f"Wrote the Exact export override to {output}")


if __name__ == "__main__":
    main()
