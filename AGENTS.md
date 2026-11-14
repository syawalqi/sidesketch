# Working on SideSketch

Native C23/GTK 4 project (`-std=c23`, GTK 4 with Vulkan default, `--renderer=cairo`
software escape, explicit `opengl` opt-in). Build with `make`; run
`make check-headless`, `make test`, `make test-ui`, and `python3 tests/integration.py`
after relevant changes (`GSK_RENDERER=cairo` for sanitized GUI runs). UI/integration
tests open temporary native windows sequentially and use isolated data. Keep the
app event driven, share installed libraries, and measure memory after changes
affecting resource use (`tests/eval_gtk4.py`, `tests/usage_resources.py`).

For live drawing, read `BRIDGE.md`. Use `sidesketch bridge list`, then
`state --session ID` before editing. Use object IDs and expected revisions,
preserve the human viewport by default, and respect BUSY/CONFLICT responses.
Do not clear or replace the user's document without an instruction to do so.
Watching receives live structured data; it does not run an AI model in the app.

For visual SideSketch tasks, load `skills/sidesketch/SKILL.md` first. It covers
visible-window startup, diagrams, UI wireframes, CLI fallback, and visual review.
Source/build-only work does not require opening a canvas.

The public app/CLI name is SideSketch/`sidesketch`. `LD_STORAGE_ID` deliberately
keeps the previous data/config directory names so existing drawings and settings
remain accessible without migration. Keep `.ldv.json` and legacy clipboard reads
compatible when changing names.

Shape string properties are immutable reference-counted strings. Replace them
with `shape_string_set` or `shape_string_take`; do not free or edit them directly.
Clones share those strings. Encoded objects and frozen snapshot parts are owned
`GBytes`; asynchronous saves and queued replies must retain their own references.
Interactive detail reduction belongs to SceneCache; exports and text facts keep
full detail regardless of the human viewport.
