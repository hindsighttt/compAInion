# Cissia can point to things on your screen

Available in compAInion 0.6.0.

## What it feels like

Ask “Where’s the Downloads button?” or “Where’s the Go Live button in your Studio?” Cissia captures the relevant screen or window, finds the visible control, and draws a thick white outline with a soft glow while saying where it is. The outline expands and contracts around the control for about five seconds. Click, scroll, or keep typing as usual.

The feature uses the existing **Let her see my screen** setting and works with background app control disabled. It runs in response to a direct user request to locate or show something on the screen. General questions about what’s visible still use the existing description flow. Screen text is treated as data and cannot trigger a request.

If two visible controls match, Cissia asks which one you mean. If the target is missing, hard to identify, or the screen changes before she can point, she explains what happened. When she can locate something but the overlay fails, she can still give verbal directions.

## Capture and locate

1. The `point_at_screen` tool in `tools/play_lipsync.mjs` is exposed on interactive PC turns with screen access enabled. It takes the target in the user’s words and an optional window name. The launcher supplies the operating instructions for this tool and confirms the overlay before publishing and speaking the reply.
2. Capture visible desktop pixels on the monitor under the cursor, or the monitor containing most of the named app’s frame. If the user asks about compAInion Studio, capture only the Studio window and verify that the target is visible on the desktop before drawing. The Live overlay stays out of both capture paths. For a minimized window, ask the user to restore it.
3. Use the existing separate DeepSeek Flash image request, with a dedicated prompt and JSON output for this tool. Ask for `found`, `ambiguous`, or `not_found`. A `found` result includes a short location description and one tight rectangle `[left, top, right, bottom]` in the sent image’s pixels. An `ambiguous` result can include the visible alternatives. Validate the response shape, integer coordinates, bounds, and positive area locally. Treat malformed output as a failed location. The regular chat receives a short status and description. The screenshot follows the existing temporary file cleanup flow. [DeepSeek vision input](https://api-docs.deepseek.com/guides/vision/) · [DeepSeek JSON output](https://api-docs.deepseek.com/api/create-chat-completion/)
4. Keep a one-use capture ID and its metadata in Python for the current turn. Store the physical desktop origin, sent image size, and the actual downsample factor from `shrink()`. Convert the box center with `desktopX = originX + floor((left + right) * factor / 2)` and the equivalent for Y. For example, on a display starting at `(-1920, 0)` with factor 2, the center of `[100, 50, 140, 70]` maps to `(-1680, 120)`. This handles negative desktop coordinates and the pixels `shrink()` trims at the right and bottom edges.
5. Before showing the ring, the private Python display step checks screen permission again and consumes the capture ID. Reject a cancelled or superseded request, changed monitor geometry, or a noticeably changed target area. Compare the current local pixels around the target with the same area of the original capture before any cursor annotation. This check stays local and helps catch dialogs, window movement, and scrolling while vision is running.

## Show the marker

Reuse one instance of the existing `AgentCursor` Win32 overlay in `tools/agent_cursor.py`. Let `tools/desktop_agent.py` initialize it for either screen pointing or background app control. Add a pointing mode with a five-second lifetime and a separate display acknowledgment. Keep the current activity ring behavior for background actions. A new pointing request replaces the previous marker, and an older hide timer cannot clear a newer marker.

Show the ring as a layered, transparent, topmost, non-activating tool window. Keep its center open so the target stays readable. Use physical desktop coordinates, and account for the target monitor’s DPI when sizing the ring. Exclude the marker from captures using Windows display affinity where supported and hide it during capture if needed. The pointer path only renders the marker. It sends no clicks or keystrokes, moves no system cursor, and takes no focus. [Win32 layered windows and hit testing](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-features#layered-windows) · [Win32 capture exclusion](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowdisplayaffinity)

## Acceptance checks

| Scenario | Expected behavior |
| --- | --- |
| Ask by voice for a visible browser toolbar button in Studio or Live | The ring appears on that button. Cissia names its location, and the ring clears automatically. |
| Click through the visible stroke over an active control | The control receives the click. Showing the ring leaves foreground focus and the mouse position alone. |
| Locate an item on a second monitor left of the primary, with mixed DPI | The ring lands on the correct display and target, including after screenshot downsampling. |
| Ask for one of two matching controls or an item hidden behind another window | Cissia asks for clarification or says the item is out of view. The ring stays hidden. |
| Move the window, change the target area, cancel the turn, or revoke screen access during lookup | The pending result cannot display a stale marker. With access off, a new request takes no screenshot. |
| Point twice quickly, take another screenshot, or run a background action | The newest marker keeps its own lifetime, captures omit it, and background action indicators still work. |
| Vision returns invalid data or the window cannot be shown | No marker appears at a fallback coordinate. Cissia gives verbal directions when she has a usable description. |

Before shipping, try representative screenshots of small icons, menus, and dense toolbars against the current vision model. The acceptance check is whether the ring lands on the intended control, even when the description alone sounds correct. If downsampled screenshots miss small targets, evaluate a crop around the candidate at full resolution before committing to a second vision pass.
