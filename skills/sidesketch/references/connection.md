# Native connection and CLI fallback

Use this guide when SideSketch MCP tools are unavailable or cannot discover the
desktop editor. Use the installed executable, found with `command -v sidesketch`
or at `~/.local/bin/sidesketch`. Do not import the project's Python test clients
or implement a new MCP client just to use the canvas.

## Desktop access

The adapter and window must run as the same desktop user with the same
`XDG_RUNTIME_DIR`. Creating a window also needs the current `WAYLAND_DISPLAY` or
`DISPLAY`. Check those specific variables; do not dump the full environment.
If a display session lacks GPU Vulkan acceleration, `sidesketch --renderer=cairo`
provides a software fallback (`opengl` is opt-in; default `auto` uses Vulkan).

Compare MCP discovery with local CLI discovery. An empty MCP result does not
prove there is no window: hosts may filter `XDG_RUNTIME_DIR` from the adapter's
environment. Use the working local CLI for the task and report the mismatch.
Do not re-register servers, restart editors, or change permanent configuration
as an incidental part of a design task.

If the runtime variable alone is absent, `/run/user/$(id -u)` is a candidate on
Linux. Verify it exists, belongs to the current user, and contains the desktop
session before passing it to the command with `env XDG_RUNTIME_DIR=...`. Do not
guess a display socket, run the editor as root, or invent a headless desktop.
If desktop access is missing, explain what is unavailable and stop before
claiming that a visible canvas exists.

An adapter can outlive an app update. A launch error referring to
`sidesketch (deleted)`, or missing HTML tools despite an installed 0.4+ executable,
indicates stale adapter state. First discover canvases again to check whether a
window was created. Use the installed executable's CLI for creation/HTML calls;
existing adapter tools can still inspect, save and edit a new canvas if they work.
Do not restart connections or reinstall the app as part of drawing. If the CLI
also fails, report that actual failure instead of repeatedly launching windows.

## Native tool calls

The CLI and MCP share schemas and revision protection. Read the relevant entries
from `sidesketch bridge tools` when constructing unfamiliar arguments. CLI agent
calls return native JSON directly, rather than an MCP `content` envelope:

```sh
printf '{}\n' | sidesketch bridge agent list_canvases
```

This returns an array; each item contains `canvas`, `name`, `pid`, and metadata.
For a new design, create a separate user-visible window. Agent command runners
can terminate their process group when a command finishes. Start the creation
command in a new session so its editor survives that cleanup:

```python
import json
import subprocess

result = subprocess.run(
    ["sidesketch", "bridge", "agent", "create_canvas"],
    input=json.dumps({"name": "Project pipeline"}),
    text=True,
    capture_output=True,
    check=True,
    start_new_session=True,
)
print(result.stdout)
```

Keep its returned `canvas` reference. For an edit, use the intended existing
canvas's reference from discovery. Do not replace it with an assumed revision 0.
Use JSON files or structured subprocess input for further calls:

```sh
sidesketch bridge inspect < inspect-args.json
sidesketch bridge compose < compose-args.json
sidesketch bridge arrange < arrange-args.json
sidesketch bridge style < style-args.json
sidesketch bridge agent apply_edits < edit-args.json
sidesketch bridge agent save_canvas < save-args.json
```

Every arguments object above needs `canvas`. Inspection and save can use
`{"canvas": REF, "include_image": false}`, with `REF` replaced by the actual JSON
object. Compose additionally needs `items`; other tools use the live schemas.
Retain each response's updated reference. Set an actor such as
`"actor":"codex-sidesketch"` on writes so shared history identifies the author.

## View images without printing base64

CLI inspection defaults to an embedded `image.data` base64 field. For routine
fact reads, set `include_image:false`. For visual review, the legacy read-only
renderer returns a private PNG path that the host's image viewer can open:

```sh
sidesketch bridge render --session SESSION_UUID
sidesketch bridge render --session SESSION_UUID --id OBJECT_ID
sidesketch bridge render --session SESSION_UUID --region 0 0 800 600
```

Use the returned `result.path`; do not print image data. Rendering preserves the
human viewport. The editor reuses that preview file, so view it before requesting
another preview. For group scopes, use `inspect_canvas` through MCP, or inspect
with the CLI and decode `image.data` into a task-specific temporary PNG. A
one-megapixel overview can make text unreadable; request a smaller region.

Save with the current full canvas reference. Inspect again after uncertain
writes, connection failures, or session switches before attempting a retry.
Do not directly rewrite the JSON file of an open document.

## Resume a saved drawing (0.5.2+)

Use MCP `open_canvas` with `{"path":"/absolute/path/drawing.ldv.json"}`.
The equivalent CLI call uses the shared catalog:

```python
result = subprocess.run(
    ["sidesketch", "bridge", "agent", "open_canvas"],
    input=json.dumps({"path": "/absolute/path/drawing.ldv.json"}),
    text=True, capture_output=True, check=True, start_new_session=True,
)
opened = json.loads(result.stdout)
```

This example uses the `json` and `subprocess` imports shown above. Resolve the
actual user-supplied path; do not use the example path literally. Inspect
`opened["canvas"]` before editing and retain each updated reference. `reused:true`
means the same resolved file was already open: its live edits and view are kept.
Otherwise a separate native editor opens; other windows are left intact.
Opening preserves saved document/object identities and HTML source metadata.
Undo history starts in memory when a file is newly opened; it is not saved in
the drawing file.

New drawings are automatically saved under the application data directory
(`~/.local/share/lazydraw-desktop/drawings` by default). In the editor, Save As
starts in the configured Documents directory's `SideSketch` folder, normally
`~/Documents/SideSketch`. Drawings already saved to a project folder start there
instead. After Save As, normal saves continue at that chosen path. Do not move
existing drawings as an incidental part of opening one.

The connector must itself have normal file and desktop access. Its permissions
can differ from a restricted agent shell: a shell display error does not prove
that the connector cannot open the file. Use the connector rather than trying
to bypass the shell sandbox. Errors distinguish file access, loading, locks,
display access, and startup failure. This operation never creates a missing file,
silently restores `.bak`, or substitutes a blank drawing. Backup recovery remains
an explicit desktop task. After cancellation or timeout, discover canvases before
retrying because the editor may still finish opening.

If an older adapter lacks `open_canvas`, check the installed CLI's `bridge tools`
and use its `bridge agent open_canvas` when supported. With an older installation,
ordinary `sidesketch /absolute/path/drawing.ldv.json` is a fallback only when the
shell has desktop access; normal desktop startup has its existing recovery
behavior. Verify the actual document/path through discovery and inspection.
If access remains blocked, report the limitation. Do not silently recreate the
drawing, restart the user's editors, or overwrite its saved JSON.

## Window visibility

`create_canvas` and a non-reused `open_canvas` launch the native editor and return its session and
PID after it becomes available. Verify it still appears in discovery after the
launching command finishes; do not mistake a short-lived test window for a
persistent shared canvas. Keep the window open for the user. If the host
offers desktop window discovery, verify that PID is mapped and activate it if
needed. Reuse the appropriate existing window for edits. Distinguish that OS
operation from `focus_canvas`, which only changes pan/zoom inside SideSketch.
Use existing desktop capabilities without installing window rules or changing
the user's desktop configuration.
