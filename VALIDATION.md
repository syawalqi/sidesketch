# Validation — 2026-11-15: SideSketch 1.0.0-dev (C23 + GTK 4)

The `1.0.0-dev` modernization ports SideSketch to `-std=c23` and GTK 4 (`gtk4 4.24.1`),
preserving `.ldv.json` formats, Home/Quiet UI, lazy Properties, virtualized Objects/Screens,
Prototypes/Play, HTML composing, 17 MCP tools, and offline/bridge exports while adding
explicit renderer selection (`CLI --renderer=auto|vulkan|opengl|cairo > GSK_RENDERER > settings > default`).

## Toolchain, correctness, and sanitizer verification

- **Clean builds (`-std=c23`):** `gcc (GCC) 16.2.1 20260810` (`0` warnings across `src/`) and
  `clang version 23.1.3` (`0` warnings across `src/`; `make CC=clang all && make CC=clang test` PASS).
  Local CI recipe (`.github/workflows/check.yml`) targets pinned Arch Linux container snapshot (`UNRUN` in hosted CI).
- **Normal & headless suites (`make check-headless`, `make check`):** `build/test` (57/57),
  `build/test-visual` (9/9), `build/test-io` (7/7), `tests/stress_fixtures.py` (6/6),
  `build/test-ui`, `tests/integration.py` (27/27), `tests/mcp.py` (13/13), `tests/html.py` (21/21),
  `tests/saved_open.py` (5/5), `tests/recovery.py` (2/2), `tests/discovery.py` (8/8),
  `python3 -m unittest tests/test_eval_gtk4.py` (7/7), and `make check-clients` (`Codex`, `Hermes`, `OpenCode` 3/3) PASS.
- **Sanitizers (`make check-sanitize`, ASan + UBSan + LSan with `GSK_RENDERER=cairo` for GUI subprocesses):** PASS.
- **Visual & accessibility inspection:** `142/142` focusable controls and full dark/light/narrow/drawer/Play visuals verified.

## Full-editor 54-run alternating cohort & backend results (`tests/eval_gtk4.py`)

Compared in 3 alternating paired cohorts per workload (`fixture-7616`, `fixture-10000`, `drawing UI design`
at zooms `0.1` and `1.0`, `base_first=2, var_first=1`, `764x736 -> 1536x827 @2x`) against GTK 3 canonical (`5007220` / `gtk3_canonical`):

- **`gtk4_editor_vulkan` (default `--renderer=auto` -> `GskVulkanRenderer`):**
  - CPU across all 30 stage medians: **`-22.8%` to `-36.1%`** vs `gtk3_canonical` (**PASS**, `<= +5%` gate).
  - `frame_interval_p95_ms`: `16.66–16.82 ms`; `presentation_interval_p95_ms`: `16.66 ms`; `draw_p95_ms`: `0.13–1.61 ms` (vs GTK 3 `1.92–12.38 ms`).
  - `settle_ms`: `100.4–457.6 ms` (**PASS**); `idle_draws = 0`; `idle_cpu = 0.072–0.079%`; `max_raster <= 3.26 MiB`.
  - Conservative process RAM peak: **`142.48–162.22 MB`** (**PASS** `<= 250 MB`); GPU VRAM delta `46.64–51.40 MiB`, GTT `23.54–31.41 MiB`.
- **`gtk4_editor_cairo` (`--renderer=cairo` -> `GskCairoRenderer` software fallback):**
  - CPU across all 30 stage medians: **`-24.1%` to `-35.1%`** vs `gtk3_canonical` (**PASS**).
  - `frame_interval_p95_ms`: `16.67–16.89 ms`; `presentation_interval_p95_ms`: `16.66–16.67 ms`; `settle_ms`: `109.6–421.0 ms` (**PASS**); `idle_draws = 0`.
  - Conservative process RAM peak: **`119.90–144.46 MB`** (**PASS** `<= 250 MB`).
- **`gtk4_editor_gl` (explicit `--renderer=opengl` -> `GskGLRenderer`, `12` runs at `z=1.0`):**
  - CPU `-9.5%` to `-25.9%` vs `gtk3_canonical`, `idle_draws = 0`, `pres_p95 = 16.66 ms`.
  - **FAIL gates:** conservative RAM peak **`264.00 MB`** (`fixture-10000`) and **`253.24 MB`** (`real-ui-design`) exceed `250 MB` (`82.88–100.12 MiB` GTT), and `half-pan settle_ms` (`555.0 ms` / `512.8 ms`) exceeds `500 ms`. OpenGL remains explicit opt-in only.
- **Retention & resource checks (post-edit):** `usage_resources.py` (`4.602, 3.856, 3.969 MiB` retained RSS/PSS `<= 5 MiB`), 20-cycle UI retention (`-5.637 MiB` RSS), `dialog_resources.py` (`1.007–1.192 MiB`), `prototype_resources.py` (`122.57 MB`, `0.177%` idle CPU), `preview_resources.py` (`2.81 MiB` delta), `mcp_resources.py` (idle `21.6–22.0 MiB`), `large_scene_ui.py` (`3.805 ms` req p95, `-3.325 MiB` RSS), `fullscreen_ui.py` (`0` idle draws, `0.0148%` idle CPU), `html_resources.py` (`released_2MiB=true`), `resources.py` (`77.59 MiB` idle). Offline 10k PNG `export` `ru_maxrss` measured `80.24 MiB` vs GTK 3 `71.55 MiB` (`+8.69 MiB` GTK 4/Vulkan ELF link floor, still `<< 250 MB`).

---

# Historical Validation — 2026-11-14: SideSketch Quiet Workspace UI

The Quiet Workspace UI update on `0.6.0` introduces the **Your drawings** Home
screen (`GtkStack` startup and return), collapsible docked **Objects/Screens**
(**F2** / **Ctrl+F**) and lazy **Properties** (**F3**) drawers closed by default,
a compact bottom drawing dock with **Shapes** and **More** popovers,
single-panel enforcement below `740 px`, Dark/Light workspace chrome and
auto-contrast Cairo canvas themes (without mutating drawing files or exports),
and `Ctrl+\` / `Ctrl+Shift+H` (`Tab` / **Show interface**) canvas-only hiding.
No new application thread or runtime dependency is added.

## Quiet Workspace UI correctness and lifecycle

- Full `make check` passed on `feat/quiet-workspace-ui`: `stress_fixtures.py`
  (6/6), `make test` (`build/test` 57/57, `build/test-visual` 9/9,
  `build/test-io` 7/7), `make test-ui`, `integration.py` (27/27 including
  `HomeBridgeTests`), `mcp.py` (13/13), `html.py` (21/21), `saved_open.py`
  (5/5), `recovery.py` (2/2), and `discovery.py` (8/8).
- Complete `make check-sanitize` (ASan + UBSan + float-cast-overflow) passed on
  all core, visual, I/O, native UI, bridge/CLI, MCP, HTML, saved-open,
  recovery, and discovery suites with leak detection enabled on non-GTK suites.
- Explicit visual inspection covered Dark and Light desktop (`1280×800`),
  half-screen (`680×760`, `640×480`), Objects/Screens, lazy Properties (single,
  none, multiple, frame, connector, inline error/revert), Home/Start screens,
  canvas-only hide/restore, and Play restoration.

## Matched 10k navigation and resource comparison

Compared on the same machine (`eDP-1`, scale `2`) with `tests/cpu_navigation.py
--regression-only` against frozen `0.6.0` control (`4d849ab`, identical
`tests/navigation_ui.c` harness SHA-256 `f9fbb84e...`) on the 10,000-object
fixture (`fixture-10000.ldv.json`, 3 alternating pairs at zooms `0.1` and `1.0`):

- During initial CP6 piloting, a CSS blurred `box-shadow` on the `GtkOverlay`
  dock triggered ~27 ms/frame software blur compositing in GTK3 (`+30.14%`
  CPU, ~40 ms presentation p95). Switching the dock overlay to an opaque fill
  with `box-shadow: none` resolved the regression.
- **Closed panels (`3 pairs × zooms 0.1, 1.0`):** `no_cpu_regressions: true`
  (aggregate fullscreen CPU `-4.20%`, worst stage `+4.85%`), `frame_gates: true`
  (median `presentation_interval_p95_ms` `17.54–18.24 ms`), `settle_gates: true`,
  `evidence_gates: true`, `idle_gates: true` (`0` idle draws). Peak RSS/PSS
  deltas vs `4d849ab` were `+2.82` to `+5.92 MiB` RSS / `+1.13` to `+4.03 MiB` PSS
  (conservative peak bound `107.43–109.82 MB`, well below the `250 MB` limit).
- **Docked Objects panel (`--panel-after`, `3 pairs × zoom 0.1`):** passed all
  gates (`presentation_interval_p95_ms` `17.40–17.62 ms`, conservative peak
  `135.34 MB`, `peak_rss +31.91 MiB` / `peak_pss +17.31 MiB`); docking reduces
  canvas allocation width so the `-4.5% to -19.5%` CPU reduction reflects fewer
  rendered canvas pixels rather than renderer speedup.
- **7.6k / 10k / 20k resources & 20-cycle retention:** `bench-7616` bound
  `104.85 MB` (`idle_cpu 0.089%`), `bench-10000` bound `109.74 MB` (`idle_cpu
  0.087%`, settled raster `19.39 MiB < 32 MiB`), `prototype-10k` bound
  `108.79 MB` (`idle_cpu 0.172%`), experimental `prototype-20k` bound
  `122.51 MB` (`idle_cpu 0.197%`); `20`-cycle warmed retention deltas on 10k
  objects were `<= +0.117 MiB` RSS / `<= +0.445 MiB` PSS across Objects,
  Properties, Hide/Restore interface, Home/Editor, and Dark/Light theme cohorts.
  Empty editor idle (`--new`): `40.82 MiB` RSS / `18.91 MiB` PSS; Home idle:
  `49.55 MiB` RSS / `25.14 MiB` PSS.

# Historical Validation — 2026-11-08: SideSketch 0.6.0 prototypes

The release adds object navigation, owned screen frames, and native clickable
prototypes. The drawing format is 5 only when those features require it; old
formats, the 17 tools, source-file protections and the 32 MiB raster cap remain.
No browser, JavaScript runtime, extra thread, or new application library is added.

## Correctness and native UI

- `make check` passed: 55 core, 9 visual, 7 I/O, native UI, 24 bridge/CLI,
  13 MCP, 21 HTML, 5 saved-opening, 2 recovery, 8 discovery and 6 fixture checks.
- The complete `make check-sanitize` gate passed during implementation. Export
  changes were subsequently checked with 55 core tests with leak detection,
  normal/sanitized frame export and source-alias checks, and native UI checks.
  Final docked/narrow/preview-layout changes passed normal and sanitized UI,
  plus fresh complete bridge/CLI and MCP runs. GUI toolkit-global leak policy
  is unchanged; core leak detection remains enabled.
- New cases exercise frame transforms exactly once, resize without reflow,
  grouping/membership validation, delete/unframe undo, format-5 backups/recovery,
  clipping after resize/undo, HTML metadata retention, cross-document clipboard
  remapping, frame-scoped exports, starting-screen precedence, link dragging,
  decorative text over buttons, scrolling/Back, BUSY protection, keyboard save,
  and camera/selection/sidebar restoration.
- Clang analysis of the four new private modules reports no warnings. The
  updated SideSketch skill passes the skill-creator validator.
- A visible isolated example passed Login → Register → Dashboard → Back and
  Escape with `G_DEBUG=fatal-criticals`. Screenshots were visually reviewed.
  At a 764-pixel window width, the docked canvas is 468 pixels wide and its
  compact toolbar fits at x=8 with width=236, before the toggle at x=410.
  All drawing tools remain in the Tools dropdown at this size.

## Resource checks

The native-2 stress drawings are copied and wrapped in three synthetic frames;
input hashes are checked unchanged. Each run includes search, 20 preview cycles,
and five-second idle samples in both editor and Play mode. The monitor samples
editor process-tree RSS/PSS and Linux high-water marks. Figures below are decimal
MB; the raster cap is binary MiB.

| Objects | Conservative peak bound | Idle CPU, editor / Play | Idle redraws, editor / Play |
| --- | ---: | ---: | ---: |
| 10,000 | 106.6 MB | 0.164% / 0.167% | 0 / 0 |
| 20,000 | 118.7 MB | 0.174% / 0.165% | 0 / 0 |

Both stay below 250 MB and 32 MiB raster storage. After warming, the last five
preview samples remain within 5 MiB of the earlier steady samples. Idle CPU
includes the test harness's 50 ms polling callback; the app adds no idle loop.
The production object limit remains 10,000; 20,000 uses an experimental binary.
These are selected fixtures on this laptop, excluding other open editors and
agent-host processes; they are not a guarantee for every drawing or export.

## Navigation comparison

The control is frozen commit `26fab73` (0.5.5), built with the same camera-timing
harness and compiler settings. The 10,000-object native-2 fixture is tested in
three alternating before/after pairs per zoom. The closed-panel study covers
zoom 0.1 and 1.0; the docked-panel study covers zoom 0.1, including half-width
and fullscreen pan, rapid zoom, paused zoom and repeated pan. The docked panel
reduces the allocated canvas width; this is a usability/regression comparison,
not a claim of equal-pixel rendering speedup.

Both studies pass every 5% CPU-regression, presentation/frame, sharpening,
evidence and idle gate. The docked-panel worst CPU increase is 4.883% in paused
zoom; its maximum median presentation p95 is 17.82 ms. The original overlay
panel missed CPU/frame limits and was replaced by docking and cached selection
synchronization. Those failed pilot results remain available locally.

`--regression-only` deliberately excludes the old optimization-only requirements
for a further 15% CPU reduction and at most 5 MiB added RAM. Their diagnostic
values remain in the raw reports. All resource runners still enforce the
250 MB process-tree ceiling; UI models are allowed to use part of that budget.
No thermal, fan-noise, power or multi-hardware guarantee is made.

Local evidence (ignored build artifacts):

- `build/prototype-check-final.log`, `build/prototype-sanitize.log`,
  `build/prototype-core-sanitize-final.log`, native/sanitized narrow UI logs,
  frame export/alias logs, and final bridge/MCP logs.
- `build/prototype-navigation.json`, `build/prototype-navigation-dock.json`
  and their raw paired artifacts include binary, harness and fixture hashes.
- `build/prototype-resources-{10k,20k}-release.json` includes binary/fixture
  hashes, samples, peak RSS/PSS, conservative bounds and idle counters.
- `build/prototype-walkthrough.log` and editor/Login/Register/Dashboard PNGs.

Optional repeat commands:

```sh
make build/test-prototype-resources build/test-prototype-resources20k
python3 tests/prototype_resources.py DRAWING_10K --output build/prototype-10k.json
python3 tests/prototype_resources.py DRAWING_20K --count 20000 \
  --binary build/test-prototype-resources20k --output build/prototype-20k.json
```

## Historical 0.5.5 validation


Camera operations and refinement source ownership now live in a private
navigation module. Rebuilding runs at most once per frame, with soft 1.5 ms
moving / 4 ms settled budgets and up to 8 ms after 200 ms without movement.
One settle source tracks the 100 ms movement deadline; stationary pan release
does not restart a coarse interval. Mapping, document switching and shutdown
cancel or resume work through the same lifecycle. Camera updates remain
synchronous for UI/bridge callers.

Scene preparation skips empty/unchanged hidden sets and unchanged label-detail
decisions; viewport emptiness uses an early-exit query. Font-DPI changes reset
cached geometry as well as label visibility. Refinement redraws only committed
patch bounds when the native raster matches the displayed camera, with a full
redraw fallback for moving/resampled views. Preview resolution, label thresholds,
pixel alignment, drawing formats, 17 MCP tools and the 32 MiB raster cap remain.

Correctness gates passed on the release candidate:

- `make check`: 6 fixture/acceptance checks; 50 core, 9 visual and 7 I/O groups;
  native UI; 23 bridge/CLI, 13 MCP, 21 HTML, 5 saved-opening, 2 recovery and
  8 discovery groups.
- `make check-headless` passed with DISPLAY/WAYLAND_DISPLAY unset.
- `make check-sanitize` passed with address/undefined/float-cast-overflow
  instrumentation. Headless leak checks remain enabled; GTK runs suppress
  toolkit-global leak reporting. No compiler warnings or sanitizer diagnostics
  were found in these final logs.
- Clang analysis passed for navigation, scene and UI with zero warnings/timeouts.
  This is affected-module analysis, not a fresh repository-wide certification.
- The new pixel regression compares persistent caches against fresh rendering
  through hidden-set swaps, font edits, undo, font-DPI changes and generations,
  including clipped patch-only redraws. It exposed the stale DPI-geometry case
  during development; that case now matches the fresh render. Native checks also
  cover a reused settle deadline, no-op zoom, stationary pan release, unmap/map,
  zoom anchoring/limits and fitting the 10k-object overview.

## Paired navigation measurement method

`tests/cpu_navigation.py` uses the same navigation harness for baseline commit
`8e7b53e` and the candidate. Native and saved native-2 fixtures each contain
10,000 objects. Before/after order alternates across three runs at overview
0.1 and detail 1.0 zoom, with half/fullscreen pans, rapid zoom, paused zoom and
a repeated fullscreen pan. Short phases follow a clock-based trajectory for
1.5 seconds, followed by a ten-second idle sample at the end of each run.
No builds, static analysis or other UI tests run alongside measurements.

Presentation statistics cover continuous requested camera motion; deliberate
pauses are assessed by sharpening latency and idle work. Unknown/missed frames
during motion remain included. Draw and presentation counts are checked so
dropping updates cannot create a passing CPU result. CPU is editor process time
as a percentage of one core, not total laptop utilization. Native driver threads
inside the process count; compositor, benchmark runners and other user windows
do not. No fan, temperature or package-power improvement is certified.

Process-tree sampling includes editor children. The conservative memory bound
sums process high-water marks that need not occur simultaneously; it is not an
observed physical-memory peak. Fixture, harness and binary hashes, failed gates,
frame maxima, per-run memory and idle data are retained in ignored build outputs.

## Results and release gate

All 24 before/after runs completed. The aggregate uses the three fullscreen
phase medians (pan, rapid zoom, paused zoom) for each fixture/zoom, equally
weighted; half-window and repeated-pan phases remain individual regression
checks. These definitions were fixed before the final run.

| Fixture / starting zoom | Pan CPU, before → after | Rapid zoom CPU | Paused zoom CPU | Peak RSS, before → after |
| --- | ---: | ---: | ---: | ---: |
| Native / 0.1 | 79.8 → 69.2% | 92.2 → 74.9% | 65.1 → 54.8% | 97.4 → 93.3 MiB |
| Native / 1.0 | 79.6 → 72.8% | 77.6 → 65.0% | 65.9 → 55.1% | 101.8 → 99.8 MiB |
| Native-2 / 0.1 | 82.4 → 71.2% | 89.1 → 76.3% | 54.3 → 48.8% | 95.5 → 93.5 MiB |
| Native-2 / 1.0 | 78.2 → 70.8% | 78.2 → 63.9% | 67.6 → 54.6% | 101.4 → 98.6 MiB |

**Aggregate CPU reduction: 14.565%, below the agreed 15% release gate.** The
runner returns failure for that gate; this is not rounded into a passing result.
Every other gate passed: no scenario median CPU regression over 5%, frame and
presentation p95 ceilings, sharpening, observed RSS/PSS/conservative memory
bounds, sufficient draw/presentation evidence, and zero settled idle redraws
with under 1% of one core during ten-second idle samples. Median memory bounds
stay within 5 MiB of controls and every sampled process-tree bound stays under
the 250 MB test budget. These are navigation workloads, not maximum-memory
guarantees for arbitrary edits, history, exports or drawings.

An initial overview pilot measured 13.7% and missed a paused-zoom timing gate.
Patch-only redraws and realistic paused-input accounting were then added to
both harness variants; the revised pilot passed, before the full repeated run
above. A final opaque-RGB viewport experiment passed pixels but showed no CPU
benefit in a matched detail pair (fullscreen pan 70.6 → 71.8% of one core); it
was reverted. The retained implementation uses the original ARGB buffers.
No new backend, preview-quality reduction or FPS cap was used to chase the gate.

Evidence: `build/cpu-{check,headless,sanitize,analyzer}.log`,
`build/cpu-final.json` and its `cpu-final-artifacts/` directory; exploratory
pilots and opaque-buffer experiment are retained separately. Source fixtures
were byte-for-byte unchanged. Hosted CI, hardware fan/power measurements and
broader renderer/backend work are outside these checks.

---

# Validation — 2026-11-07: SideSketch 0.5.4 audit fixes

Audit findings A1–A6 and A8 are addressed. A7 is reduced through focused
file-I/O, document-recovery and client-transport extractions; UI/navigation,
clipboard and dispatch restructuring remain maintenance work. No drawing-format
migration, runtime dependency, new MCP tool or render-budget change is included.

Final verification on this Linux/GTK desktop:

- `make check` passed: 3 stress-fixture checks; 49 core, 9 visual and 7 file-I/O
  groups; native widget scenarios; 23 bridge/CLI integrations; 13 MCP checks;
  21 HTML checks; 5 saved-opening, 2 desktop recovery and 8 discovery groups.
  The native UI suite includes the 10k-object overview, still retaining
  3,150,724 raster bytes within the unchanged cache cap.
- `make check-headless` passed with DISPLAY and WAYLAND_DISPLAY unset, covering
  core/visual/I/O, fixtures, protocol, discovery and both HTML compiler profiles.
  The Ubuntu 24.04 workflow is parsed and pinned to an upstream checkout revision;
  **hosted CI has not run** because this work has not been pushed.
- `make check-sanitize` passed on the final source with address, undefined and
  float-cast-overflow instrumentation, including saved opening, recovery,
  discovery and HTML helper tests. Leak checks are enabled for core, visual,
  I/O, protocol, discovery and compiler tests; GTK runs disable leak reporting
  for retained toolkit globals. Final logs contain no sanitizer diagnostics,
  compiler warnings or GTK critical messages.
- All **17 production C translation units** received Clang static analysis;
  final results have **zero warnings and zero timeouts**. The original loader
  invariant is explicit, the two dead stores are gone, and new module warnings
  prompted descriptor/error guards plus caller-owned PNG stream cleanup. This
  result does not prove absence of memory or ownership defects.
- All 27 test Python files parsed; 9 tracked JSON files and both XML/SVG files
  parsed. Workflow YAML and `git diff --check` passed. Built ELF has PIE,
  non-executable stack, stack protection, RELRO and BIND_NOW.
- Codex's actual app-server discovered all 17 catalog tools, exercising the
  repaired required-name smoke assertion. The optional combined host check did
  **not** pass: Hermes exceeded 45 seconds while bootstrapping dependencies in
  its temporary profile; that profile was cleaned up. Separately, OpenCode
  reported no configured MCP servers. Those host checks remain unverified;
  no user host configuration was changed.
- Installed 0.5.4 reports 17 tools. The stripped editor is 336,264 bytes and
  HTML helper 80,072 bytes (libraries and documentation are additional). Both
  installed binaries passed ELF hardening checks; installed guides match this
  checkout. An installed-MCP smoke check reused a private saved drawing with
  unchanged document identity and source bytes. Existing user windows and
  long-running MCP adapters require reopening/reconnection to load the update.

Earlier gate attempts exposed an outdated saved-open expectation (inaccessible
discovery now reports FILE_ACCESS before launch), a pointer-coordinate equality
assertion and one deadline-fixture failure during a concurrent executable rebuild.
The assertions were corrected without weakening gesture immutability, and the
final normal and sanitizer gates ran without concurrent executable replacement.

## Short 10k-object resource comparison

One isolated sample per executable, frozen 0.5.3 versus final 0.5.4, using the
same generated version-2 drawing: 10,000 labelled rectangles, one move and an
explicit save. CPU work/builds and other test windows were finished for the
final sample. Editor plus child processes were sampled from startup; separately
spawned CLI clients, MCP hosts, compositor and the user's other windows are
excluded. This is an open/edit/save check, not a full workload or idle benchmark.

| Metric | 0.5.3 | 0.5.4 |
| --- | ---: | ---: |
| Sampled peak RSS | 71.9 MiB | 72.7 MiB |
| Sampled peak PSS | 47.7 MiB | 47.4 MiB |
| Open | 0.624 s | 0.624 s |
| Explicit save | 0.162 s | 0.149 s |
| Sampled editor/child CPU time | 0.92 s | 0.93 s |

RSS counts resident mapped memory; PSS apportions shared pages. Peaks are
sampled independently. Short-lived processes can escape the CPU sampler.
One sample does not establish a speedup, maximum-RAM guarantee or fan/power
improvement. It shows the measured safety update's small memory increase in
this case; a full performance matrix was intentionally not repeated.

Evidence is in ignored `build/audit/`: `release-check-final.log`,
`release-headless.log`, `release-sanitize-verified.log`,
`final-analyzer-summary.json`, `release-clients.log`, `release-opencode.log` and
`io-resource-{baseline,final}.json`. Tests use private drawings and windows;
user drawings were not modified. Hardware power-loss behavior, fuzzing, external
dependency/CVE review and Figma paste remain outside this validation.

---

# Audit fixes — transport deadlines, 2026-11-07

Client transport, discovery, CLI orchestration and editor launching are now in
bridge_client.c, separate from the bridge server and its private HTML jobs.
Nonblocking socket I/O uses one monotonic ten-second call deadline, including
opening's initial/final discovery; peer probes have a one-second cap. Incomplete
scans return explicit errors, targeted reuse can ignore unrelated stalled peers,
and existing watch streams have no deadline after their handshake. Response
shapes, revision checks and uncertain-write guidance remain compatible.

Passed: 23 native bridge/CLI integrations, 13 MCP checks, 5 saved-file opening
checks and 5 new headless discovery scenarios. The new timing case spends about
four seconds discovering delayed peers before pausing editor startup, and still
returns the total-deadline TIMEOUT around ten seconds. Other cases cover partial
scans with no launch, healthy ownership beside a stalled peer and an owner whose
initial layout is still opening. Paused-startup fixtures now select the tested
binary's GCC ASan runtime before the interposer, preserving instrumentation.

Evidence: build/audit/stage2-{integration,mcp,saved-open,discovery}.log.

---

# Audit fixes — file safety and recovery, 2026-11-07

Shared file_io/document_io modules now protect exports by file and parent
identity, pin destination directories, create exclusive random temporary files,
refresh backups for drawing formats 1–4, and sync files/directories. Recovery
preserves a good backup and retains dirty recovered content plus an explicit
save failure when the original cannot be written. Immutable async snapshots
carry the recovery backup policy. Drawing formats and MCP tool names are intact.

Stage checks: 49 core, 9 visual and 6 new I/O regression groups passed; native UI,
22 existing bridge integrations and 2 actual desktop-startup recovery tests passed.
The I/O cases cover aliases, hard links, predictable-temp symlinks, parent-alias
changes, concurrent targets, injected write/fsync/rename/directory-sync failures,
HTML backup metadata, all format upgrades, and recovery retries/Save As. Export
failures remain explicit; optional preview warnings now identify the PNG stage.
Power-loss hardware behavior was not experimentally certified.

Evidence: build/audit/stage1-{core,ui,integration,recovery}.log and fix-io.log.

---

# Validation — 2026-11-07: SideSketch 0.5.3

Navigation now returns to settled rendering after 100 ms without movement,
even while a pan control remains held. Pan release, Space release and focus
loss share the refinement path. Existing progressive work and raster limits
remain in place; no perpetual refresh timer was added.

Zoom is 0.001–800% across UI and bridge/MCP framing. Fit Drawing uses the actual
available viewport, including distant negative-coordinate objects. Small zoom
percentages retain precision. Camera coordinates accept ±1 billion for framing
margins; drawing object/region coordinate limits and file formats are unchanged.

Focused checks passed: 49 core and 9 visual tests, native UI tests including
held-pan settling, Space/focus release, minimum zoom rendering and anchoring,
zoom limits, and fitting/rendering a 10,000-object drawing, plus 22 real bridge
integration tests including deep zoom and MCP-tool scoped focus through the
shared CLI transport. The 10k overview retained 3,150,724 raster bytes, within
the unchanged 32 MiB cap; this is cache memory, not total application RAM.

An initial UI check was interrupted by focus from a concurrently opened test
window; final UI and integration runs were sequential. The new scoped-focus
check exposed the old camera-coordinate restriction, which was fixed and the
integration suite rerun successfully. Logs: `build/navigation-{build,core,ui,
integration}.log`. Given the user's remaining usage budget, no extended timing
matrix, separate MCP protocol sweep, or sanitizer run was performed. Tests used
temporary drawings/windows; user drawings were not edited.

---

# Validation — 2026-11-06: SideSketch 0.5.2

Added `open_canvas` to the shared MCP/native CLI catalog (17 tools). Existing
resolved file paths reuse their live canvas, including human edits; unopened
files use a separate native editor with a bounded private startup response.
Strict startup acquires the document lock before loading, preserves saved
identity and HTML metadata, waits for the initial layout/fit, and never restores
a backup or falls back to a blank document. An additive `opening` state flag
prevents discovery from reusing a window before that initial fit completes.
Ordinary desktop opening retains its previous recovery behavior.

Save As now starts in the configured Documents directory's SideSketch folder
for internally managed drawings, or in the current folder for project drawings.
Automatic initial saves remain internal. Existing files were not migrated.
The SideSketch skill, connection tutorial, MCP guide and bridge guide describe
the new workflow, revision handling, errors, old-adapter fallback and save paths.

Focused validation passed:

- `make test`: 49 core and 9 visual tests.
- `make test-ui`: native interactions, clipboard/export regressions, and actual
  Save As dialogs selecting isolated Documents/SideSketch and project folders.
- `python3 tests/integration.py`: 21 bridge/CLI tests.
- `python3 tests/mcp.py`: 13 protocol/canvas tests, including updated discovery.
- `python3 tests/saved_open.py`: five scenario groups covering saved identity,
  revision, object order/connectors, full HTML metadata, unchanged source and
  backups, exact-path/symlink reuse, live edits/view preservation, concurrent
  openers, CLI parity, missing/relative/unreadable/oversized/malformed/locked
  files, display failure, bridge startup failure, timeout and cancellation.
  A test-only GTK interposer pauses startup deterministically; resuming the
  editor after the status reader closes verifies it survives a broken pipe.
- Skill creator validation passed using `/usr/bin/python`; the default Python
  environment lacks the validator's YAML dependency. No dependency was installed.
- Clean build and `git diff --check`; no compiler or GTK critical warnings in
  the focused logs.
- Installed 0.5.2 reports 17 tools. A separate temporary drawing opened and
  inspected through the installed CLI with unchanged source bytes; installed
  documentation matches the repository.

The first focused run exposed a concurrent-open readiness race; the next run
exposed the initial fit occurring after success. Both were fixed and the final
saved-file run passed. Temporary windows/drawings were cleaned up. User drawings
were not opened, recreated, or edited for testing.

Logs: `build/saved-open-{build,core,ui,integration,mcp}.log` and
`build/saved-open.log`. One small five-object editor snapshot is recorded in
`build/saved-open-memory.json`: RSS 55,436 KiB, PSS 26,882 KiB. This excludes the
MCP host and is not a heavy-workload or total-app benchmark. No stress matrix or
new CPU/large-scene performance claims are made for this update.

---

# Validation — 2026-11-05: SideSketch 0.5.1

Copy as SVG is a selection-only clipboard action in the main menu and Ctrl+Shift+C.
It renders in memory as transparent, pixel-unit SVG with outlined text and
light-canvas automatic label colors. Native object data remains on the clipboard
for SS-to-SS paste; standard Ctrl+C keeps its existing behavior. Each representation
is limited to 4 MiB. Old clipboard data survives empty/busy/oversized/error cases.
The native drawing format and CLI/MCP interfaces are unchanged.

Focused checks (short runs; no large-scene benchmark sweep):

- 49 core and 9 visual/SVG tests pass, including valid vector XML, gradients,
  outlined Unicode labels, negative coordinates, actual ink bounds for 32-unit
  arrow strokes, output limits, and export document immutability.
- Native UI clipboard round trips pass: SVG MIME, explicit UTF-8 plain text,
  native payload, subset selection, detached external connector endpoints,
  SS paste/link remapping, standard Ctrl+C, viewport preservation, and failure
  cases leaving the old clipboard intact.
- An initial browser-text MIME test exposed GTK line-ending normalization.
  The explicit browser text targets now return the original SVG bytes; the
  affected normal and 2× sanitizer UI checks were rerun and pass.
- 21 real bridge/CLI integration tests pass.
- Targeted export sanitizers and the UI suite at 2× display scale pass with
  address/undefined/float-cast-overflow instrumentation. Export leak checks are
  enabled; UI leak reporting is disabled for toolkit globals.
- The actual clipboard SVG and a decorated export were parsed and rasterized by
  the installed independent SVG renderer, then visually reviewed. No PNG image,
  SVG text node, marker or pattern is used by accepted vector-copy output.

The user chose to verify the final paste in Figma Design personally. Actual
Figma clipboard import has **not** been verified here; local clipboard/export
validation does not establish Figma integration success. Figma's documented SVG
clipboard workflow is at https://help.figma.com/hc/en-us/articles/360040030374-Copy-assets-between-design-tools.

No new CPU/RAM benchmark claims are made for 0.5.1. SVG generation happens only
when requested; clipboard buffers are released on replacement. CPU/heat work
remains a separate performance priority. The measurements below belong to 0.5.0.

---

# Validation — 2026-10-30: SideSketch 0.5.0

The native-2 upgrade adds uniform corners/pills, ellipse backgrounds, alpha
backgrounds, linear gradients and single-object SVG icons. Existing native-1
pages retain their profile unless explicitly upgraded. Source and native edits
still pause/resume/undo together. Appearance controls, CLI/MCP schemas, format 4,
and rich clipboard data use the same immutable geometry and Cairo paint path.
No browser, persistent importer DOM, second raster cache, or new service is added.

All raw measurements, binary/source hashes, failed attempts, and gate results are
in [visual-results.json](visual-results.json). Source provenance and installed
notices are in [THIRD_PARTY.md](THIRD_PARTY.md).

## Correctness and compatibility

- `make check`: 46 core, 9 visual/SVG, 21 integration, 13 MCP, 21 HTML,
  3 fixture tests, and native UI interactions passed. UI also passed at 2× scale
  and with the toolbar initially hidden.
- Address, undefined-behavior and float-cast-overflow sanitizer suites passed.
  Leak checking passed for core/model/visual and compiler tests. GTK suites
  disable leak reporting for toolkit globals; they still run the sanitizers.
- Tests cover transparent gradient pixels/hard transitions, normalization,
  analytic arc references, SVG commands/transforms/bounds/hit tests, asymmetric
  connectors, recoloring/restoration, oversized/unsupported input rejection,
  storage/undo, profile migration, rich clipboard remapping, pause/resume, and exports.
- An actual frozen 0.4 editor was tested against the final normal and sanitized
  helper. Old requests without a profile retain native-1 and reject new syntax
  atomically. Modern editors always pass a profile. This default compatibility
  adjustment followed the RAM runs; explicit native-2 outputs were compared
  between the measured and final helpers and were identical for three fixtures.
- The ORBIT showcase was authored through `compose_html`, visibly opened,
  reviewed as a native export, checked across all 75 objects with zero warnings,
  and saved with its native-2 source unpaused. It contains 14 vector objects.
  Reusable source: [examples/native2-showcase.html](examples/native2-showcase.html).

Installed 0.5.0 was checked separately: six installed-helper/editor tests passed,
including vector recolor/save/reopen/exports and profile migration. The installed
editor is 316,176 bytes and the helper 77,480 bytes (stripped); the public catalog
has 16 tools. Installed third-party notices and example files match the source.

## Resource and navigation study

Benchmarks use private copies of the 7,616-object snapshot, exact 10,000 objects,
and an experimental 20,000-object build. The production limit stays 10,000.
The feature page contains 393 objects, including 90 gradient pills and 30 SVG
icons; the real-snapshot case therefore totals 8,009 objects. The 10k/20k feature
cases retain those exact final counts. Three RAM repetitions per case/variant
were followed by one confirmation repetition per final-build case/variant.
Variants include plain controls, native features, and equivalent HTML-owned features.
The real source snapshot and protected Capstone drawing were unchanged.

| Scene with feature page | Native features: observed peak MB | HTML: observed peak MB | HTML: conservative bound MB |
|---|---:|---:|---:|
| 8,009 | 188.9 | 192.2 | 251.2 |
| 10,000 | 199.3 | 202.4 | 265.2 |
| 20,000 | 243.1 | 246.0 | 333.3 |

RSS sums shared mappings across editor/helper/CLI/MCP processes and can double
count shared pages. Observed peaks are sampled simultaneous totals. Conservative
bounds also include high-water-mark sums to cover short-lived processes missed
between samples; they are upper bounds, not observed concurrent usage. MB is
decimal here. These are measured workloads, not universal worst-case ceilings.
There is no total-process 250 MB cap.

- Final unused-feature idle overhead: 0.125 MiB RSS and
  0.030 MiB PSS; both pass the 1 MiB gate.
- After removing features and evicting history, the largest positive retained
  difference from the plain control was 0.809 MiB; all cases pass 2 MiB.
- 36 final-build/0.4 navigation runs cover three repetitions per unchanged scene
  at zoom 0.1 and 1. Each runs half/fullscreen pan, rapid zoom, paused zoom,
  repeated fullscreen pan, group dragging and edits/undo/redo. Nine additional
  final-build runs exercise the feature-rich page, separately from the unchanged
  scene regression comparison.
- Every unchanged-scene pan p95 gate passes. Worst median frame ratio:
  1.000540×; worst median presentation ratio: 1.004195×
  (both below 1.10×). Pan frame p95 remains approximately 16.67 ms.
- Maximum sampled raster allocation: 4.791 MiB; all runs pass 32 MiB.
- Every completed stage and maximum gap is retained. Editing/undo at experimental
  20k can still cause pauses around 280 ms in both old and new versions; this
  release does not promise that every operation stays within one frame.
- One initial RAM cleanup attempt omitted required object revisions. The editor
  correctly rejected it. That failed harness attempt is retained, the request
  was fixed, and all cases were rerun. No failed observations were deleted.

## Reproduce

Build normal and stress/navigation/resource test targets before running the
studies. Preserve a 0.4 binary set in `build/visual-before` for the paired study.
Run the studies serially on the same display; concurrent UI workloads distort
timing. The scripts only edit temporary drawings.

```sh
python3 tests/html_resources.py DRAWING --output build/visual-resources.json \
  --baseline-binary build/visual-before/sidesketch \
  --source tests/fixtures/html/native2-heavy.html \
  --cases real 10000 20000 --variants plain native html \
  --release-features --cycles 10 --runs 3
python3 tests/visual_navigation.py DRAWING --output build/visual-navigation.json
python3 tests/visual_rich_navigation.py build/visual-resources.json \
  --output build/visual-rich-navigation.json
python3 tests/helper_compat.py --baseline build/visual-before/sidesketch
```

The SideSketch skill reference was updated and its validator passed. New effects
remain a bounded native subset: no browser runtime, SVG filters/masks/clipping,
path-point editor, or arbitrary website compatibility. HTML export remains separate.

---

## Retained 0.4.0 validation

This release adds agent-authored [native-1 HTML/CSS](HTML.md). A bounded,
short-lived native compiler produces ordinary editable shapes; it exits before
committing them. The editor retains immutable source and element mappings,
shared with history/saves. Native revisions pause HTML replacement. Source,
shapes and paused state undo together; detachment keeps the shapes. The normal
10,000-object limit remains. There is no total-process 250 MB ceiling.

Checks pass: **45 core, 3 fixture/report, 21 integration, 13 MCP and 15 HTML
checks**, normal/2×/hidden-toolbar native UI, and the address/undefined/float-cast
sanitizer suite, including core/model/protocol and valid-helper leak checks.
The experimental 20k build passes all 45 core checks. HTML checks cover typography
at 96/144 DPI, supported layout/cascade, diagnostics, stable IDs, source persistence,
pause/resume/detach, native connectors, source-only history, dry-run/atomic failure,
CLI/MCP/scoped exports, responsiveness, cancellation, disconnect and shutdown.
Mobile, desktop and long-page native exports were visually reviewed.

## Matched resource study

All **24 runs** completed: fresh 363 objects, a private 7,616-object drawing
snapshot plus the same page (7,979 total), exactly 10,000 and experimental 20,000.
Each has three native controls and three HTML variants with identical resulting
native objects. Every run performs **20 revisions**, half-window/fullscreen
navigation at 10/25/100/60% zoom, undo/redo, full state, render, SVG/PNG/text export,
save and reopen. Loaded, paginated, saved and reopened object data/counts match;
HTML source is recovered exactly. Source/original drawing hashes remain unchanged.

Memory includes editor descendants, one MCP adapter and registered CLI clients,
excluding test runners, compositor and agent hosts. MB below means 1,000,000 bytes;
MiB means 1,048,576 bytes. Peak columns are maxima over three runs. PSS apportions
shared mappings; RSS sums count them more than once. Sampling can miss short-lived
processes. The conservative bound also includes compiler-reported high-water RSS
plus editor/MCP high-water values around compilation. These can come from different
times and include launch high-water values; that bound is not observed simultaneous
physical memory and should not be presented as the compiler's added RAM cost.

| Final objects | Native observed RSS | HTML observed RSS | HTML observed PSS | HTML conservative bound | Released RSS delta |
|---|---:|---:|---:|---:|---:|
| Fresh 363 | 121.3 MB | 129.3 MB | 78.7 MB | 146.0 MB | +0.20 MiB |
| Snapshot + page: 7,979 | 198.0 MB | 196.9 MB | 146.2 MB | 273.2 MB | -2.76 MiB |
| 10,000 | 207.1 MB | 205.4 MB | 153.7 MB | 285.5 MB | -3.16 MiB |
| Experimental 20,000 | 261.7 MB | 257.1 MB | 205.5 MB | 343.5 MB | -6.25 MiB |

Unused HTML support adds **120 KiB RSS / 80 KiB PSS** in the median of three
matched blank-editor comparisons against the preserved pre-feature executable,
passing the ≤1 MiB target. For every resource case, median RSS/PSS after detachment
and history eviction stays within **2 MiB** of its native control. Release is
measured in the same process that performed all imports, after 101 ordinary edits;
reopening is checked separately. Sources/member maps are shared between unchanged
revisions. The test page adds 37,499 saved bytes for source/mappings.

End-to-end HTML update p95 (median over three runs) is **101 / 144 / 147 / 192 ms**
for fresh/7,979/10k/20k, versus **25 / 44 / 50 / 75 ms** for a direct native label
update. The HTML path includes MCP transport, compilation and a whole-page
transaction; these are not isolated compiler timings. Identical synchronized
source/options skip the helper. CPU sampling includes process births but can
underestimate very short-lived clients. Navigation CPU below uses the editor's
process CPU clock instead.

## Matched displayed navigation

All **36 native navigation runs** completed: three repetitions × two starting
zooms × two variants × three larger cases. Saved native/HTML object data is
identical except revision counters. Each run measures half-window/fullscreen pans,
rapid and paused zoom, repeated fullscreen pan, 184-object group dragging and
edit/undo/redo. Canvases are 764 × 715 and 1536 × 817 logical pixels at 2× backing
scale. All **18 comparisons** pass the ≤10% median-p95 regression target for both
frame clock and backend presentation intervals. Every run remains under the 32 MiB
raster budget and records zero final idle redraws. This measures incremental HTML
metadata overhead on matched scenes, not a universal smoothness claim at 20k.

| Final objects | Overview fullscreen p95, native / HTML | Detail fullscreen p95, native / HTML | HTML overview CPU, one core |
|---|---:|---:|---:|
| Snapshot + page: 7,979 | 16.668 / 16.668 ms | 16.669 / 16.670 ms | 65.3% |
| 10,000 | 16.668 / 16.669 ms | 16.667 / 16.668 ms | 66.3% |
| Experimental 20,000 | 16.667 / 16.666 ms | 16.667 / 16.673 ms | 72.7% |

P95 intervals are not average FPS. The original real-drawing HTML paused-zoom run
had one **1,049 ms frame gap**, with an 8.1 ms maximum draw, no text layouts and
0.001 ms maximum work slice in that stage. Its cause remains unattributed. A paired
native/HTML rerun did not reproduce it (paused-zoom maxima **16.7 / 32.1 ms**).
Both original and recheck data remain in the report; the original was not excluded.
HTML edit/undo worst frame gaps still reach **117 / 148 / 320 ms** for 7,979/10k/20k.
Cold first-canvas maxima are **289 / 309 / 507 ms**. Historical retention and dense
20k limitations below remain open. The HTML-overhead passes do not erase them.

The [complete machine-readable report](html-results.json) retains all final runs,
source/binary hashes, rechecks, budgets and excluded-harness-attempt reasons.
Measurements describe this Ryzen 5 5500U machine and workload, which repeats
content/fonts from one real drawing snapshot. They do not bound arbitrary files.

```sh
make check check-sanitize
make build/test-html-resource build/test-html-resource20k build/test-navigation-ui build/test-navigation-stress20k
python3 tests/html_resources.py DRAWING --output build/html-study.json --runs 3 --cycles 20 --resume
python3 tests/html_navigation.py build/html-study.json --output build/html-navigation.json --resume
```

The first pilot lacked CLI dispatch in its test driver and was excluded. A later
attempt correctly failed because the nominal half-window was 1,100px wide; the
harness now explicitly sizes and verifies the pinned test window. Corrected final
runs verify both sizes. Raw private drawing copies, logs and exports stay in ignored
`build/`; user drawings are not committed or installed.

---

The sections below are historical studies recorded before 0.4. Their references to
installed versions, ceilings and unchanged executables describe those study dates.

# Capacity study — 2026-10-29: 7,616 / 10,000 / experimental 20,000 objects

This follow-up tests capacity; it does not install an update or raise the normal
editor's **10,000-object limit**. The installed version remains **0.3.1**. The
1,000-shape resource case below is a small baseline; previous navigation and
heavy-use measurements already used the actual **7,616-object** drawing.

The study uses an immutable private copy of that drawing and exact 10,000- and
20,000-object fixtures. Complete copies retain geometry, labels, styles and group
membership, with prefixed IDs/references. Partial copies close connector endpoint
dependencies. Distributed copies shift horizontally; overlapping copies occupy
the same coordinates. Counts, unique IDs, reference targets, labels, saved object
data and reopened data are checked, including pages beyond object 10,000 in the
experimental build. This retains a realistic mix but repeats content/fonts; it
does not bound arbitrary unique text, stroke-heavy files, or all objects on screen.

Each of the five cases has three heavy-use runs and six native navigation runs:
three beginning at 10% overview and three at 100% detail. Each heavy run performs
three zoom/edit/undo/redo/autosave/render/SVG/PNG/text-export/full-state/save cycles
and reopens the saved private drawing. Each native run exercises half-window and
fullscreen pans, rapid and paused zoom, a repeated fullscreen pan, a 184-object
group drag, and edits/undo/redo. Native measurements use 764 × 715 and 1536 × 817
logical canvases at 2× backing scale. Visible spatial-index candidates are sampled
every 30 draws; these are bounding-box candidates, not exact painted-object counts.
The additional query cost is recorded and included in frame intervals.

Budget failures are distinct from workload completion: conservative combined
process RAM must stay at or below **200 MB**, the raster pool at **32 MiB**, and
retained RSS-plus-swap and PSS-plus-swap growth at **5 MiB** between the first and
third completed heavy cycles. Normal pan median p95 frame-clock **and backend
presentation** intervals must stay within 10% of the matched real-document control.
All runs and failed budgets are retained. The 20k target only overrides the object
limit; request/batch/command/document/history/raster/response-queue limits remain.

Cold first-canvas and raster-completion times, frame/presentation stalls, operation
latencies and CPU are retained separately from warmed pan p95. Native stage CPU
uses the process CPU clock; combined CPU samples editor descendants and registered
CLI processes from `/proc`. The latter can underestimate short-lived client CPU.
Memory accounting includes editor descendants and CLI clients, excludes test
runners/compositor/agent hosts, and uses sampled RSS plus the existing conservative
per-process high-water bound. These measurements describe this workload and machine.

All **15 heavy runs** completed with exact load/page/full-state/save/reopen counts
and matching saved/reopened object data. No full-state response hit the unchanged
8 MiB queue limit. The source drawing and installed executable remain unchanged.

| Drawing/layout | Combined peak bound | Maximum retained growth | 200 MB / 5 MiB gates |
|---|---:|---:|---|
| Real 7,616 | 168.2 MB | 5.23 MiB | pass / **fail** |
| 10,000 distributed | 170.5 MB | 6.16 MiB | pass / **fail** |
| 10,000 overlapping | 172.5 MB | 6.63 MiB | pass / **fail** |
| Experimental 20,000 distributed | 228.1 MB | 10.41 MiB | **fail / fail** |
| Experimental 20,000 overlapping | 223.2 MB | 17.78 MiB | **fail / fail** |

The final settled editor RSS was about **130 MB** for the real drawing, **132 MB**
for 10k, and **171–174 MB** for 20k. Peak bounds also include native CLI clients
during work. The 20k peaks stayed below the user's 250 MB ceiling in these runs,
but exceeded the stricter 200 MB study gate. They are not universal bounds.
Repeated-work retention failed even on the real-document control. Three cycles
do not distinguish bounded cache warming from a leak; that cause remains open.
This workload uses a different viewport/zoom sequence and edit target from the
earlier five-cycle release check below, so those historical retention figures are
not interchangeable with this study.

The first navigation attempt exposed a **test-harness startup race**: loading 20k
objects could let the editor's initial fit execute after the benchmark set its
requested zoom. Those navigation attempts are excluded from timing conclusions
and retained locally in `build/stress-study-pre-zoom-fix.json`. The harness now
sets its view after the queued initial fit, records starting/ending zoom, and
asserts the requested zoom throughout every pan. All **30 corrected navigation
runs** completed with those assertions; the heavy-use measurements are unaffected.

| Drawing/layout | Fullscreen overview p95 | Fullscreen 100% p95 | Overview candidates sampled | Overview CPU, one core |
|---|---:|---:|---:|---:|
| Real 7,616 | 16.696 ms | 16.665 ms | 753–765 | 77.1% |
| 10,000 distributed | 16.822 ms | 16.665 ms | 1,616–1,623 | 80.5% |
| 10,000 overlapping | 16.765 ms | 16.668 ms | 753–765 | 78.5% |
| Experimental 20,000 distributed | **19.692 ms** | 17.225 ms | 3,101–3,121 | 83.0% |
| Experimental 20,000 overlapping | **18.846 ms** | 17.706 ms | 1,506–1,530 | 82.5% |

Timings are medians of three per-run p95 frame-clock intervals. Both 10k layouts
pass every half/full/repeated-pan comparison, for both frame clock and backend
presentation timing. Both 20k layouts pass the 100% detail comparisons but **fail
the fullscreen overview and repeated-overview comparisons**. The overlapping 10k
partial copy adds no candidates in this particular view; total count alone is
not a measure of local density. Inverting p95 intervals does not give average FPS.
CPU above measures active panning, not idle or whole-machine utilization.

Cold first canvas reached **459 ms** for the real drawing, **559 ms** for 10k and
**974 ms** for 20k; first raster completion reached **809 / 965 / 1,632 ms**.
The first paint itself could take **343 ms** at 20k. Worst edit/undo/redo frame
stalls were **200 / 266 / 551 ms** for real/10k/20k respectively; group-drag p95
reached **29.9 / 31.8 / 33.6 ms**. Final raster refinement settled within about
101 ms after the last active stage; save/cleanup completion reached 1.52 seconds.
Every corrected run passed the sampled raster budget check and recorded zero
redraws during its final idle observation. Smooth pan p95 does not eliminate cold
or edit stalls. The 20k experiment is therefore not an overall performance pass.

Measurements were made on an AMD Ryzen 5 5500U (12 logical CPUs, about 7.1 GiB RAM),
Linux 7.2.5-3-omarchy, GTK 3.24.52, Cairo 1.18.6 and Pango 1.58.2.

Checks pass: **42 core, 3 fixture/report, 21 integration and 13 MCP tests**, normal,
2× and hidden-toolbar native UI checks, and the default address/undefined/float-cast
sanitizer suite including core/model/protocol leak checks. The experimental build
also passes all **42 core, 21 integration and 13 MCP tests**. Boundary regressions
accept exactly 10,000/20,000 objects and reject one additional object/load without
changing the existing drawing. MCP catalog offset maxima are 10,000 and 20,000
for the respective builds. These functional passes do not override the failed
resource/timing gates above. Original drawing and installed executable SHA-256
checks match their pre-study values; the installed executable is still 262,544 bytes.

Reproduce without installing either experimental binary:

```sh
make all build/test build/test-navigation-ui build/sidesketch-stress20k build/test-navigation-stress20k build/test-stress20k
build/test -p /storage/object-count-limit
build/test-stress20k -p /storage/object-count-limit
python3 tests/stress.py DRAWING --output build/stress-study.json --runs 3 --cycles 3 --resume
```

Raw fixture copies, per-run JSON, logs and any partial stages stay under ignored
`build/stress-study-artifacts/`. Interrupted runs can resume; `--retry-errors`
appends retry attempts without removing previous failures.
The tracked [capacity results](stress-results.json) retain all 45 validated jobs,
their measurements, binary hashes, per-run gates and the excluded-attempt audit.

# Validation — 2026-10-29: SideSketch 0.3.1

This release adds automatic distant-overview rendering and reduces duplicate
model, loading, save and bridge-response allocations. Native editing features,
100-step/8 MiB history, document formats, exports and CLI/MCP schemas remain
compatible. The editor version is now **0.3.1**; no new runtime library, font,
browser engine or permanent helper is installed.

## Interactive detail

At zoom **20% or below**, the settled canvas uses half native resolution in each
dimension. It returns to native resolution at **25% or above**, retaining the
current mode between those thresholds. Shapes and connectors remain visible;
overview strokes have a minimum width of one overview-buffer pixel.

Labels hide below a projected **5-pixel font size** and return at **6 pixels**.
Initial visibility requires 6 pixels. Point-to-pixel conversion uses the Pango
font-map DPI and logical screen zoom, independent of raster/backing scale.
Readable headings remain visible; hidden standalone text uses up to three subtle
placement bars. Hidden box labels create no placeholder inside the box. The fast
nominal-size check avoids building a layout merely to decide that text is tiny;
fitted sizes are cached when measurement is needed. Exact bounds/picking may
still require measurement. Current/preview pixels, unfinished work and drag
snapshots invalidate when their detail changes.

Normal-detail rendering, selection, editing, saved labels, exports, agent renders
and measured text facts keep their complete content. Larger zoom restores text
by readability; returning to native canvas resolution does not force tiny text
on. Progressive navigation previews and the combined **32 MiB raster pool** remain.

## Ownership and bounded work

- Shape strings are immutable GLib reference-counted strings. Clones share them;
  replacements use explicit setters. Encoded objects are immutable GBytes, with
  exact packed source comparisons preserving mutation detection.
- Frozen document snapshots hold encoded segments and their exact byte count.
  Size validation no longer allocates another complete JSON string after each
  edit. Autosave workers own snapshot references, not mutable Shapes. Temporary
  files are synced before replacement; backup validation and atomic rename remain.
- Loading consumes and releases individual object trees while preserving nested
  point arrays and validation. JSON-GLib still receives the bounded input buffer;
  this eliminates the complete object DOM alongside the model, not the input
  bytes themselves. Invalid/truncated input never replaces the active drawing.
- Ordinary full-state replies freeze objects/metadata within one main-loop turn.
  Nonblocking vectored socket writes drain a queue of immutable segments, retaining
  ownership through concurrent edits or client disconnects. The 8 MiB queue cap,
  framing, object order and revision consistency remain. Expensive fact requests
  still calculate full facts on demand.
- Allocator cleanup shares one callback for refinement, large replies and native
  export-dialog close, coalescing after 500 ms without interaction, pending refinement
  or saving. Live font caches remain. Cleanup cancels during shutdown.

## Measurements

Baseline is **e8f0550 (0.3.0)**, tested against the same private **7,616-object**,
2,744,447-byte drawing. The original remains byte-for-byte unchanged. Fullscreen
measurements use 1536 × 817 logical pixels and 2× backing scale.

| Measurement | 0.3.0 | 0.3.1 |
|---|---:|---:|
| Default navigation peak combined RSS | 128.3 MB | 107.1 MB |
| Settled overview raster | 19.15 MiB | 4.79 MiB |
| Heavy workload observed combined RSS peak | 181.8 MB | 159.7 MB |
| Heavy workload conservative bound | 186.7 MB | 164.8 MB |
| Fullscreen pan frame-clock p95 | 16.8 ms | 16.7 ms |
| Rapid zoom frame-clock p95 | 17.1 ms | 17.3 ms |
| Artificial edit/undo/redo frame-clock p95 | 50.0 ms | 35.8 ms |

All three heavy runs passed the 200 MB conservative gate. After five repeated
zoom/edit/undo/redo/render/SVG/PNG/text-export/full-state cycles, retained growth
was 2.0–2.5 MiB RSS and 2.0–2.5 MiB PSS, below the 5 MiB gate. Settled editor RSS
was about 123 MiB, versus 135 MiB in the earlier full-state workload. The **150 MB
stretch target was not reached**. The final shared-cleanup workload was rechecked
at 155.6 MB observed / 162.6 MB conservative, with 2.1 MiB retained growth.
Cold edit bursts still reached approximately
200 ms. A 184-object drag remained about 30 ms p95.

Three matched baseline/updated pairs at 100% initial zoom passed the normal-detail
responsiveness gate: median p95 frame-clock and backend presentation intervals
for half-window, fullscreen and repeated fullscreen pans stayed within 10%.
Fullscreen frame-clock medians were 16.666 ms before and 16.665 ms afterward.
The 10% overview drag/edit stages performed zero glyph draws and zero text-layout
creations for their exercised objects. Counters do not imply all bounds/fact work
can skip layout or that previously warmed font caches are immediately reclaimed.

The older fullscreen test, including its extra offscreen buffer, passed three
cycles and settled at 102.4 MiB RSS. Ten-second idle CPU was 0.013% of one core,
with zero redraws and no pending save/refinement. Two processes each opening eight
export dialogs retained at most 0.047 MiB RSS and 0.120 MiB PSS after warmup.
Blank RSS remained 53.4–53.6 MiB. The 1,000-object plus 8,000-point-stroke case
settled near 59 MiB. The stripped executable is **262,544 bytes**.

MB is decimal; MiB is binary. Combined sampling includes editor descendants from
every task and separately launched native CLI clients. Test runners, agent hosts,
compiler, browser and compositor are excluded. Kernel RSS/high-water counters can
briefly lag smaps_rollup: reported bounds are at least the larger of sampled RSS
and captured high-water sums, and the sampler now uses each process's larger
current/high-water value. These are measured workload bounds, not an enforced
limit for arbitrary files, fonts, DPI, windows or concurrent clients.

## Checks and artifacts

**41 core, 21 integration and 13 MCP tests pass**, as do normal/2×/hidden-toolbar
native UI checks and the address/undefined/float-cast sanitizer suite. Full core,
model and protocol leak checks remain enabled; GTK-global leaks are excluded.
New regressions cover threshold hysteresis and DPI, overview raster savings,
text restoration, avoiding layouts for hidden text, shared-string independence,
frozen saves surviving mutation/destruction, unknown metadata/nested points,
truncated/invalid/duplicate-ID loads, and a slow watcher receiving its old frozen
state before a newer change event. Dropping slow clients also leaves the editor
responsive. Existing reference pixels, text centers, export output and asynchronous
save/close behavior continue to pass.

One new lifetime test exposed a pre-existing empty-input JSON parser assertion.
All parser entrypoints now handle an absent root. The desktop's lingering test
crash notice was checked against coredumpctl: its stack/timestamp matched that
corrected test failure, not a later application crash. Subsequent suites pass.
The actual isolated native overview was captured through the compositor and
visually reviewed; the notice is unrelated to the displayed fixture.

Raw summaries, ownership payload diagnostics, matched runs and commands are in
[ram-031-results.json](ram-031-results.json). Logical model payload counts exclude
allocator/container overhead; font-library cache bytes are not independently
attributed by rendering counters. Detailed local artifacts are `build/031-*`.
The previous section's reproduction commands still apply; add `--zoom 1` to the
native navigation driver for the full-detail comparison.

---

# Historical validation — 2026-10-28: viewport RAM reduction

The native editor now retains viewport images instead of world-tile banks.
A combined **32 MiB owned raster pool** covers current/previous images, scratch
work, moving-selection overlays and the grid. During navigation, previews use
one quarter of native resolution in each dimension: roughly one sixteenth of
the pixels. After 100 ms without view input, native-resolution patches replace
them progressively. Shapes and labels use the same destination transform.
Integer pixel shifts preserve the sample lattice through fractional pans;
coarse snapshots are never repeatedly resampled into other coarse snapshots.
Offscreen pixels are not prewarmed or retained. Anonymous mapped pixel buffers
return directly to the OS when discarded. Oversized backing stores reduce
resolution to fit the pool, including at rest when native pixels cannot fit.

Native Cairo window/chrome icons avoid SVG decoder helpers during ordinary
editing. Serialization uses exact packed snapshots rather than duplicate Shape
structures and string/point allocations. Backup validation discards array
payloads while validating the complete JSON syntax. CLI replies preserve the
complete wire output while parsing only status/pinning/revision metadata;
full `state` output also avoids a second complete document tree. Drained large
reply buffers are released. On glibc, unused allocator pages return once the
editor is quiet; live font/layout caches remain available.

## Measurements

A private copy of the saved **7,616-object**, 2,744,447-byte drawing was used.
The source remained byte-for-byte unchanged. Baseline `09cb240` and the final
build used the same native frame-clock test at 1536 × 817 logical pixels with
2× backing scale. The initial half-window scenario was 764 × 715.

| Measurement | Baseline | Updated |
|---|---:|---:|
| Combined navigation peak RSS | 254.9 MB | 128.0 MB |
| Owned raster pool ceiling | 128 MiB | 32 MiB |
| Fullscreen pan: frame-clock p95 | 16.7 ms | 16.7 ms |
| Rapid zoom: frame-clock p95 | 31.3 ms | 17.1 ms |
| Zoom bursts with pauses: frame-clock p95 | 20.7 ms | 16.9 ms |

All seven navigation scenarios fit the **200 MB test gate**. Moving fullscreen
pan raster storage was 1.20 MiB; the final sharp viewport was 19.15 MiB.
Long pans into blank regions also fit the gate (127.9 MB peak); subsequent paused
zoom there reached 30.6 ms p95. A 184-object drag remained around 30 ms p95.
The artificial continuous edit/undo/redo scenario measured 48.8 ms p95 versus
36.9 ms baseline; its cold maximum was 183 ms versus 198 ms. Transactions and
index rebuilding still include synchronous work. These cases remain limits,
not a claim of 60 Hz under every workload.

Three repeated edit/undo/redo/render/SVG/PNG/text-export runs measured up to
184.0 MB combined RSS and a conservative 188.4 MB bound. All passed the retained
memory gate; final RSS/PSS decreased relative to the first completed cycle.
A final run extending the workload with full CLI state reads measured 181.8 MB
RSS / 186.7 MB conservative, also with no retained growth. Samples include the
editor, its descendants from every thread, and separately launched native CLI
clients. The conservative bound sums kernel high-water marks of active
processes. Test runners, compilers, desktop/compositor and agent hosts are outside
this accounting. MB is decimal; MiB is binary. These are workload measurements,
not an enforced whole-process limit for arbitrary files, DPI or clients.

Blank editor RSS was about 53.4 MiB. The 1,000-object/8,000-point-stroke workload
settled around 70 MiB. Two processes each opening eight export dialogs retained
at most 0.024 MiB RSS after warmup. The older fullscreen test, including its
extra offscreen test buffer, passed three cycles and settled at 121.5 MiB RSS.
Its ten-second idle sample used 0.014% of one CPU core with zero redraws and no
pending save or refinement. The stripped executable is 258,320 bytes; no new
runtime library or browser engine is installed.

## Verification and reproduction

All **38 core, 20 integration and 13 MCP tests pass**. Native UI passes normally,
at 2× scale, with the toolbar hidden, and through the accessible native close
button. Address, undefined and float-cast sanitizer suites pass. All core tests
run with leak detection enabled, using test-only public Pango/Cairo teardown;
GTK suites exclude library globals, while protocol tests retain leak detection.
Regression checks cover exact packed-cache mutation detection, malformed backup
JSON, streamed full/compact revision tracking, complete nested CLI state output,
preview-to-sharp pixels, fractional embedded-label centers, cancellation,
hidden/deleted objects, giant viewports, and the shared raster budget.
The actual isolated fullscreen window was captured through the compositor and
visually reviewed after settling.

The initial broader resource gate exposed a 236 MB peak and later a 12 MiB
retained rise. Both were corrected before installation; the audit preserves
those failures and the passing results. Raw summarized measurements and commands
are in [ram-optimization-results.json](ram-optimization-results.json).
Local detailed logs/screenshots are `build/ram-final-*`,
`build/ram-navigation-release.*`, `build/ram-longpan-release.*`,
`build/ram-usage-{release,with-state}.*`, and `build/ram-visible-window.png`.

```sh
make check
GDK_SCALE=2 python3 tests/run-ui.py
SIDESKETCH_TEST_TOOLBAR_HIDDEN=1 python3 tests/run-ui.py
make check-sanitize
make build/test-navigation-ui build/test-fullscreen-ui build/test-dialog-resources
SIDESKETCH_FULLSCREEN_BIN=build/test-navigation-ui python3 tests/fullscreen_ui.py DRAWING --memory-limit-mb 200 --output build/navigation.json
SIDESKETCH_FULLSCREEN_BIN=build/test-navigation-ui python3 tests/fullscreen_ui.py DRAWING --long-pan --memory-limit-mb 200 --output build/long-pan.json
python3 tests/usage_resources.py DRAWING --runs 3 --memory-limit-mb 200 --output build/usage.json
python3 tests/dialog_resources.py DRAWING --runs 2 --output build/dialogs.json
```

Earlier sections below describe previous cache implementations and budgets.

---

# Historical validation — 2026-10-28: fullscreen panning and progressive zoom

Interactive paints now compose cached pixels and schedule missing content;
there is no synchronous shape/text fallback for zoom holes or large jumps.
Tile construction resumes between individual shapes in low-priority callbacks,
using soft deadlines of 1.5 ms during navigation and 4 ms afterward. A complete
old viewport remains available during rapid zoom reversals, and completed new
tiles replace it progressively. Expired work is cancelled on target changes,
edits, document/generation changes, and hidden-selection changes. Invalidation
covers both generations, including reorder operations. Only complete tiles are
published. Layout-cache scopes end before yielding to the event loop.

Nearest-neighbour sampling avoids bilinear filtering of the whole backing store
on fractional pans. The canvas background is painted only where neither bank
covers it, avoiding a redundant fullscreen memory pass. Shapes and labels still
share one destination transform and one bitmap. Existing tiles, preview tiles,
staging, and drag overlays share 127 MiB, with 1 MiB reserved for the grid.
Oversized backing stores reduce tile resolution to keep the working set bounded.

## On-screen measurements

The earlier tests timed off-screen paints and warmed tiles between timed frames;
they did not establish actual display cadence and used integer-only pan steps.
The new optional navigation test drives actual GTK draws through the frame clock,
records draw durations and work callbacks, and retains completed GDK frame timings
for backend-reported presentation intervals. It tests fractional diagonal pans,
continuous zooming, zoom bursts with settling pauses, and repeated fullscreen
panning. Test windows, config, and drawing files are isolated. The sizing helper
reapplies asynchronous configure requests before sampling.

A matched 7,403-object copy at 1536 × 817 logical pixels and native 2× backing
scale measured:

| Scenario / p95 | Previous build | Updated build |
|---|---:|---:|
| Fullscreen fractional pan: drawing | 15.6 ms | 5.5 ms |
| Fullscreen fractional pan: frame-clock interval | 32.4 ms | 16.7 ms |
| Zoom bursts with pauses: frame-clock interval | 50.0 ms | 20.1 ms |
| Zoom bursts with pauses: drawing | 34.2 ms | 7.9 ms |

The actual open drawing was rechecked: it now contains **7,616 objects** and has
a different saved path from the older benchmark. A fresh private copy and its
current viewport were tested separately. Fullscreen pan drawing p95 was
5.8–5.9 ms, frame-clock interval p95 16.7 ms, and backend presentation interval
p95 about 17.7 ms. Rapid zoom scenarios had frame-clock p95 19.0–20.3 ms and
maximum gaps below 32 ms in that run. Work callbacks peaked around 3.0 ms during
continuous input and 4.9 ms in the settling scenario. The raster samples were
30–68 MiB. This supports approximately 60 Hz warmed fullscreen panning on this
machine; rapid zooming can still miss a refresh. Individual Cairo/Pango calls
are atomic, so deadlines are not hard real-time limits. Initial spatial-index
construction also remains synchronous (the cold headless paint can take about
80 ms on this drawing); it is separate from warmed navigation. Newly exposed regions
can briefly show background as content fills, and moving previews may pixelate.

## Checks

- All 35 core tests pass, including the prior embedded-label center comparisons
  at 1×/2×, fractional transforms, positive/negative coordinates, and drag overlays.
- Progressive regressions cover cold paint without raster generation, expired
  deadlines, edits interrupting unfinished tiles, rapid 10–800% reversals,
  retained preview coverage, progressive filling, preview deletion/hiding, and
  document generation reset. Settled pixel references explicitly await completion.
- Native UI passes normally, with `GDK_SCALE=2`, and with the toolbar initially
  hidden. All 19 integration and 13 MCP tests pass.
- The complete address/undefined/float-cast sanitizer suite passes, including
  native UI, integration, MCP, model leak checks and protocol leak checks.
  Dedicated leak-enabled progressive-cancellation, progressive-preview and
  raster-budget runs also pass.
- The separate native interaction/resource benchmark passed three fullscreen
  cycles: final RSS/PSS were about 207/168 MiB, stable between the last two
  cycles, including its additional full-size off-screen buffer. Retained raster
  buffers were about 62 MiB. Settled ten-second idle CPU was 0.014% of one core,
  with zero redraws and no pending save/prewarm. The actual displayed navigation
  process sampled roughly 114–183 MiB RSS without that extra buffer. These are
  workload measurements, not universal memory bounds. Native shown/hidden
  toolbar screenshots were visually checked from the isolated current drawing.
- The headless benchmark now includes integer and fractional horizontal/diagonal
  pans. It reports cold paint separately from readiness and includes one bounded
  construction step inside each pan/zoom sample instead of hiding a full warmup.

Useful commands:

```sh
make check
GDK_SCALE=2 python3 tests/run-ui.py
SIDESKETCH_TEST_TOOLBAR_HIDDEN=1 python3 tests/run-ui.py
make check-sanitize
make build/test-navigation-ui build/test-fullscreen build/test-fullscreen-ui
SIDESKETCH_FULLSCREEN_BIN=build/test-navigation-ui python3 tests/fullscreen_ui.py DRAWING --x X --y Y --zoom Z --output build/navigation.json
build/test-fullscreen DRAWING
python3 tests/fullscreen_ui.py DRAWING --output build/fullscreen-ui.json
```

Local artifacts are `build/progressive-*.log`, `build/progressive-*.json[l]`,
`build/navigation-presented-{baseline,final}.json`, and
`build/navigation-current-presented.json`. Private drawings and screenshots are
not tracked. Measurements below are historical and describe their earlier
rendering implementation and timing method.

---

# Historical validation — 2026-10-28: embedded-label alignment

The settled interactive renderer could shift a block's geometry relative to its
label after zooming. On the real drawing's “Tambah” buttons at 43.3838% zoom and
2× scale, direct rendering centered the text while recording-surface replay
introduced a 4.5-pixel horizontal and 2.5-pixel vertical offset. Rebuilding the
raster cache reproduced the same error, so the 100 ms preview delay was not its
cause. The native GTK context correctly reported 2× scale.

Interactive tiles now paint visible shapes and text together directly at the
destination transform. The spatial index supplies candidates in stacking order;
intermediate vector recordings and their batch machinery have been removed.
Text layouts are reused only during immutable drawing batches and released
at their end. Translated selections use a transparent raster overlay under the
same 128 MiB raster budget as the tiles and grid pattern. Oversized selections
fall back to direct, spatially culled drawing. Resizing and connectors with
stationary endpoints retain their direct drawing behavior.

Zoom previews reuse cached pixels and draw only genuinely missing cells. An
explicit coverage check avoids laying out text behind an empty complex Cairo
clip; very large zoom jumps use a bounded direct fallback. Final tile generation
and drag snapshots honor the native transform, including widget translation and
rendering scale. File contents, label settings, exports, public bridge/MCP schemas,
and the persistent toolbar toggle are unchanged.

## Correctness and checks

- The new embedded-label regression fails against the previous renderer and
  passes the fix. It compares glyph/box centers and box positions with an
  independent fresh render, within one physical pixel. Cases cover large positive
  and negative coordinates, fractional dimensions/pan, native widget translation,
  four zoom levels, 1×/2× scale, settled zoom sequences, initial drag images, and
  reused translated overlays.
- Raster invalidation comparisons now draw their reference shapes directly,
  rather than sharing the recording-replay implementation under test. Existing
  image tolerances were not relaxed.
- Existing coverage includes multiline/shrink/wrap layout, style/alignment,
  geometry, tile seams, transparency, attached connectors, edit/undo/redo,
  cache eviction, budget limits, and prewarm completion. Added checks cover
  oversized drag fallback and large zoom jumps.
- `make check`: 33 core checks, native UI, 19 integration tests, and 13 MCP tests
  pass. Native UI also passes with hidden-toolbar startup and 2× scale.
- Sanitizer suites cover address, undefined-behavior, and float-cast errors;
  model, empty-tile budget, and oversized-drag checks run with leak detection.

## Performance and resources

The same private 7,403-object input copy is used; it is not committed. At
1536 × 864 and 2× scale, overview and closer warm pan p95 are 9.5–9.7 ms and zoom
preview p95 is 12.2–12.3 ms. Cold tile generation remains about 168–344 ms for
those two views. The headless benchmark's non-raster mode now measures direct
spatial drawing, rather than the removed vector-recording cache.

The actual native fullscreen UI (1536 × 817 logical canvas, 2× scale) measured
7.2–7.7 ms pan p95, 11.9–13.9 ms while moving a 184-object group, and 19.9–21.5 ms
transaction p95 across three fullscreen cycles. Retained raster buffers were
about 64 MiB, within the 128 MiB limit. RSS settled around 188 MiB and PSS around
153 MiB, including the benchmark's full-size offscreen image, with no growth
between the final two fullscreen cycles. A settled ten-second sample used
0.02% of one core and produced zero canvas redraws. These are measurements on
this machine and drawing, not general frame-rate or process-memory guarantees.

```sh
make check
SIDESKETCH_TEST_TOOLBAR_HIDDEN=1 GDK_SCALE=2 make test-ui
make check-sanitize
make build/test-fullscreen build/test-fullscreen-ui build/test-large-scene
build/test-fullscreen DRAWING
python3 tests/fullscreen_ui.py DRAWING --output build/label-native.json
build/test-large-scene DRAWING
```

Local evidence is in `build/label-*.log`, `build/label-*.json[l]`, and diagnostic
images under `build/`. Benchmarks use isolated drawing copies. Earlier records
below describe previous implementations and resource budgets.

---

# Historical validation — 2026-10-28: fullscreen canvas and toolbar visibility

The interactive canvas now retains 512 × 512 physical-pixel tiles with two-pixel
gutters, an LRU eviction policy, and a maximum **128 MiB raster-buffer budget**
(including the grid pattern). Tiles include the background and dot grid so warm
navigation copies painted pixels. Old and new visual bounds invalidate affected
tiles after edits, insertion/deletion, reordering, undo/redo, connector changes,
and drag visibility changes. Document identity, rendering scale, and settled
zoom/phase changes reset the tile cache. Failed tile allocation falls back to
vector rendering. Exports keep their existing vector/strip rendering.

Rapid zooming reprojects the cached image uniformly, then paints sharply after
100 ms without view input. Newly exposed uncached regions use vector rendering.
An optional one-tile border is prewarmed in low-priority GTK callbacks with an
8 ms work budget checked between tiles; callbacks stop when finished or during
interaction. A single cold tile may exceed that budget. Idle rendering is event
driven. Text layout and hit geometry remain in document coordinates.

The top-right button and Ctrl+\ toggle the toolbar without changing the drawing,
tool, selection, zoom, or pan. Visibility persists in the optional application
setting `toolbar_hidden`, defaulting to false. The toggle remains available when
collapsed and in fullscreen; narrow layouts move Export into the file menu.
No document format, public bridge/MCP schema, or library dependency changed.

## Measurements

Benchmarks edit only temporary copies of the real 7,403-object drawing. The
headless matrix covers 764 × 751 and 1536 × 864 logical canvases, rendering scales
1×/2×, and zoom 0.1/0.433838. P95 uses 40 pan frames and 48 zoom frames anchored
at the viewport center. The comparison retains the same vector batches; the new
repeating grid pattern is used in both modes, so it does not claim the additional
grid improvement over the earlier per-dot implementation.

| Fullscreen workload | Vector path | Raster path |
|---|---:|---:|
| Overview pan, 1× | 44 ms | 4.3 ms |
| Closer pan, 1× | 15 ms | 4.4 ms |
| Overview pan, 2× | 99 ms | 9.5 ms |
| Closer pan, 2× | 40 ms | 10.1 ms |
| Overview zoom, 2× | 185 ms | 12.1 ms |
| Closer zoom, 2× | 59 ms | 12.4 ms |

At 2× fullscreen scale, warm pan frames use about 9 ms of process CPU time and
55–64 MiB of raster buffers in this workload. Initial rendering is still roughly
150–380 ms; first serialization is about 148 ms and warmed serialization about
3 ms. These cold costs are reported separately from warm interaction latency.

The native benchmark exercises the actual UI drawing and motion handlers at
fullscreen, with a 184-object moving group and twelve alternating transactions
per cycle. Three fullscreen cycles measured roughly 7–9 ms pan, 15–20 ms drag,
and 19–24 ms transaction p95. RSS settled around 230 MiB and PSS around 203 MiB,
including the benchmark's full-size offscreen image; memory remained stable
between repeated fullscreen cycles. A settled ten-second idle sample used
0.02% of one CPU core, with zero canvas redraws and no pending save or prewarm
work. Idle sampling excludes screenshots and the initial cache fill. These are measurements on this machine and
this drawing, rather than a general memory ceiling or frame-rate guarantee.

## Checks and reproduction

- 31 core checks, native UI at default/2× scale, 19 integration tests, and 13 MCP
  tests pass. Address/undefined-behavior suites pass; model and headless tile/grid
  checks also pass leak detection.
- Raster checks cover seams and fractional phases, both rendering scales,
  transparency, changed text, connectors, create/delete/reorder, undo/redo,
  drag-hidden objects, document generation, grid toggle/alignment, zoom-preview
  fallback, settled pixels, LRU eviction, budget enforcement, and prewarm completion.
- UI checks cover visible/hidden startup, persisted settings, button/shortcut
  operation, popover closure, compact sizing, and preservation of drawing state.
- The test-window helper now uses the supported floating toggle with an exact
  PID/address check. It changes only temporary test windows and installs no rules.

```sh
make check
SIDESKETCH_TEST_TOOLBAR_HIDDEN=1 GDK_SCALE=2 make test-ui
make check-sanitize
make build/test-fullscreen build/test-fullscreen-ui
build/test-fullscreen DRAWING
python3 tests/fullscreen_ui.py DRAWING --output build/fullscreen-ui.json
```

Local measurements and logs are `build/fullscreen-*.json[l]` and
`build/fullscreen-*.log`; build artifacts and private drawings are untracked.
Earlier validation below describes the previous release and its earlier budgets.

---

# Historical validation — 2026-10-27: large-canvas rendering and editing

The editor now keeps runtime visual bounds, object/group indexes, a spatial grid,
and ordered Cairo vector recordings in batches of at most 256 objects. It skips
batches outside the viewport and reuses unchanged batches across edits, insertion,
and deletion. Hit testing retains the existing precise geometry checks. Moving
selections reuse a translated vector overlay when attached endpoints allow it.
All objects and text remain editable at every zoom; no detail is suppressed.

Atomic transactions clone changed objects, preserve untouched objects, and record
only affected objects in undo history. Cached JSON is checked against exact shape
values. Autosave writes one immutable revision snapshot on a worker; further
requests coalesce. Only saving the current revision clears dirty state. Explicit
save, close, and document switching drain the writer and save the latest revision.
Failures retain dirty state and the existing backup/recovery behavior. File format,
bridge/MCP schemas, limits, and shared-library dependencies are unchanged.

## Measured workload

Measurements used an isolated copy of the user's actual 7,403-object drawing.
No private drawing is committed. Values below describe this machine and workload,
including a 764 × 751 viewport at 10% zoom; they are not universal guarantees.

| Measurement | Before | After |
|---|---:|---:|
| Warm redraw | 136–139 ms | 19–24 ms p95 |
| Headless transaction | about 1,323 ms | 20–23 ms p95 |
| Native edit acknowledgment, p95 | 1,456 ms | 82 ms |
| Main-loop request, p95 across autosave | 69 ms | 10 ms |
| Warm snapshot serialization | — | 3–5 ms |
| Precise hit query, p95 | — | 0.15 ms |
| Settled native RSS | 121.32 MiB | 148.16 MiB |
| Settled native PSS | 94.33 MiB | 115.20 MiB |

The added RSS is 26.84 MiB and PSS 20.87 MiB, within the agreed +32 MiB budget.
Across three edit/pan/zoom/autosave cycles, RSS settled between cycles two and three;
total first-to-last growth was 7.06 MiB RSS and 3.27 MiB PSS. Initial cache fill and
first visits to uncached areas still require layout/recording work. Vector replay
can produce small antialias differences at fractional zoom; PNG export retains
its exact existing pixel comparisons and bounded strip renderer.

## Verification and reproduction

- 27 core checks, native UI at normal and 2× scale, 19 integration checks, and
  13 MCP checks pass.
- Address/undefined-behavior suites pass, including leak checks on 11 model tests.
- Coverage includes spatial spill entries, cached versus direct pixels across
  zoom/device scales, changed/deleted/reordered objects, rollback/undo, dependent
  connectors, direct serialization-cache mutations, non-owning document views,
  concurrent edits during a delayed save, pending writes, explicit drain, and
  failed-save recovery. A synthetic 9,999-object copy measured 24 ms redraw,
  28 ms transaction, and 0.15 ms picking p95.

```sh
make check
GDK_SCALE=2 make test-ui
make check-sanitize
make build/test-large-scene
build/test-large-scene DRAWING
python3 tests/large_scene_ui.py DRAWING --binary build/sidesketch --output build/large-ui.json
```

Both benchmarks copy their input before editing. The headless benchmark reports
warm p95 over 40 frames/queries and 20 transactions; the native benchmark exercises
three cycles and reports process memory. Local raw records are `build/perf-*.log`
and `build/perf-*.json`. Earlier validation below describes earlier releases and
resource budgets, rather than this new large-document cache budget.

---

# Historical validation — 2026-10-24: SideSketch 0.3.0 local MCP

## Delivered and installed

The native C executable now includes an event-driven stdio MCP adapter with 13
tools. It connects to the existing private desktop bridge without initializing
GTK in the adapter. Tools return bounded JSON facts and inline PNG previews from
the same committed revision. Canvas identity/revision checks, edit locks, atomic
batches, bounded history, and the existing human viewport are preserved.

Both requested creation layers are included: row/column/grid placement,
alignment, spacing and shared style patches; and editable buttons, labeled
inputs and cards built from ordinary shapes. Layout is applied once, without
resizing existing objects. Shared styling is a batch patch rather than a persistent
token binding. The document remains version 2 and existing CLI operations remain
available. Remote MCP transport and persistent constraint layout remain deferred.

The menu launcher uses `~/.local/bin/sidesketch`. Save and reopen existing editor
windows to load 0.3; older running windows report `UPGRADE_REQUIRED`. Test canvases
use isolated data and do not replace or edit human drawings.

## Verification

- `make check`: 20 core checks, native UI scenarios, 19 legacy bridge/CLI tests,
  and 13 MCP tests passed.
- `make check-sanitize`: the same suites passed address, undefined-behavior and
  float-cast checks. Ten model checks and three headless MCP protocol tests also
  passed with leak detection enabled. GTK/Pango runs disable leak detection
  because those system libraries retain global font caches.
- `GDK_SCALE=2 make test-ui`: passed. Normal tests use the actual 1.25× compositor.
- Clang analysis of agent, MCP, bridge, main and UI modules: no diagnostics.
- Cases cover modern/legacy discovery, headless schemas, malformed and oversized
  frames, partial UTF-8, cancellation/EOF during bridge IO, stale references and
  pages, locks, atomic failure, expanded limits, history/undo/redo, recipes,
  alignment/distribution/grid geometry, contrast, overflow, scoped exports,
  preview failure after commit, raw command revision tracking, and separate
  canvas creation.

Native host checks against the installed executable passed without invoking a
model: Codex 0.164.0 discovered 13 tools through app-server; Hermes connected and
discovered 13 tools; OpenCode 2.0.16 lists SideSketch connected through its service.
Claude Code is not installed; setup instructions are provided in `MCP.md`.
These checks validate tool negotiation, not the quality of every model's designs.

All three installed hosts are registered using their native add commands. Other
settings were compared with private backups and preserved. Backups are under
`~/.local/state/sidesketch/mcp-setup-0.3.0-20261024-163446/`; they are not committed.
Reconnect/restart agent hosts to load the updated tools. OpenCode's service was
returned to the normal global configuration after an isolated test; its existing
TinyFish connection is also present.

## Memory and storage

MiB from `/proc/PID/smaps_rollup`; RSS includes shared pages, PSS apportions them.
All samples had zero swap. The editor comparison uses identical isolated workloads
and 1100 × 715 canvases, with three idle runs and one heavy run per executable.

| Editor workload | 0.2 RSS | 0.3 RSS | 0.2 PSS | 0.3 PSS |
|---|---:|---:|---:|---:|
| Empty, median | 58.90 | 59.02 | 39.29 | 39.49 |
| 1,000 labeled shapes | 65.92 | 65.83 | 46.31 | 46.27 |
| Plus 8,000-point stroke | 70.64 | 69.94 | 51.03 | 50.38 |
| After editing and undo/redo | 70.64 | 69.95 | 51.03 | 50.39 |

All editor phases pass the +5 MiB gate; idle RSS remains below 80 MiB.
The adapter was measured separately in three runs, using 60 recipes (140 shapes),
five cycles of ten image inspections plus a style edit, then three simultaneous
adapters. External agent-host memory is excluded.

| MCP measurement | Range across three runs |
|---|---:|
| Idle adapter RSS / PSS | 14.04–14.13 / 4.89–4.96 MiB |
| Warmed adapter RSS / PSS | 17.14–17.27 / 7.33–7.43 MiB |
| Additional RSS/PSS retained after first cycle | at most 0.07 MiB |
| Recipe editor plus three adapters, total PSS | 53.30–53.47 MiB |

The adapter passes the 40 MiB idle and 5 MiB repeated-growth gates. Exactly one
private preview file was reused and cleaned on shutdown. These bounded workloads
do not establish a memory ceiling for every document or client.

No runtime packages, fonts, models or new shared-library dependencies were added.
The executable still links the same 16 direct libraries. The installed file
payload remains within the original 151,835-byte payload plus 256 KiB allowance;
exact executable and installation sizes are recorded in
`mcp-resource-comparison.json`. Build binaries, test artifacts, client hosts,
private configuration backups and drawings are excluded from that payload.

## Reproduction and records

```sh
make check
GDK_SCALE=2 make test-ui
make check-sanitize
python3 tests/resources.py
python3 tests/mcp_resources.py
SIDESKETCH_TEST_BIN="$HOME/.local/bin/sidesketch" python3 tests/client_smoke.py
```

`mcp-resource-comparison.json` preserves the matched editor and three adapter runs.
Raw local logs are `build/mcp-full-check.log`, `build/mcp-sanitize.log`,
`build/mcp-ui-scale2.log`, `build/mcp-analysis.log`, and
`build/mcp-client-smoke.log`. The previous executable is preserved as
`build/sidesketch-02-mcp-baseline`. Client registration details, checksums and
backup locations are in the untracked `build/mcp-registration.json`.
The project uses local Git; no remote or upload was created.

---

# Historical validation — 2026-10-24: memory and export follow-up

**Installation update — 2026-10-24:** The tested SideSketch 0.2.0 build is now
installed at `~/.local/bin/sidesketch`, and the app-menu launcher points to it.
The installed binary was verified to match `build/sidesketch-release` exactly.
The measurements and installation status below describe the earlier validation
run, before that subsequent installation.

## Result

The export popup now defaults to **560 × 420 logical pixels**, with Advanced
collapsed. Its body scrolls within the monitor work area; action buttons remain
outside the scroller. Format visibility is applied before the window is mapped.
A stable 160-pixel image preview avoids creating additional font-cache entries
when Advanced expands. Changing from text to an image format clears the hidden
text buffer as well as its cached string. On glibc, closing the popup calls
`malloc_trim(0)` once to return freed pixel-buffer pages to the OS. A diagnostic
measured roughly 6 MiB less settled RSS with this cleanup. Live font caches are
retained. Public document and bridge formats are
unchanged. Your live drawing/session and the installed executable were untouched.

## Real-document memory measurements

Three independent runs per executable used temporary copies of the same saved
**226-object drawing** (SHA-256 `39096ac5e3abbba8b9c139a0333fa6709930cc51f4f703d1b299d252b514edab`), with the same
**1100 × 715 canvas**. Every run repeated five cycles of 24 zoom/pan positions,
10 edits, 10 undo/redo pairs, four live previews, and SVG/PNG/text export.
All samples had zero swap. RSS includes shared pages; PSS apportions them.

| Workload | Before RSS MiB | After RSS MiB | Before PSS MiB | After PSS MiB |
|---|---:|---:|---:|---:|
| Freshly opened 226-object drawing | 63.66 | 63.79 | 32.03 | 32.24 |
| After five repeated workloads | 83.54 | 83.72 | 52.51 | 53.06 |

The editor's warmed working memory is effectively unchanged. After the first
cycle, four more cycles retained **2.55–3.18 MiB RSS**
and **3.32–3.88 MiB PSS**, passing the 5 MiB gate
(including swap). No continuing rapid growth appeared in these workloads.
Zooming accounted for roughly 15 MiB of the initial increase. The separate,
headless allocator probe retained about 23 MiB after zooming; clearing the
Pango font-map cache reduced active allocations to about 11 MiB. Heap-reserved
memory stayed allocated, so cache flushing does not imply equivalent RSS savings.
Those resets are diagnostic only; the editor keeps its normal font caching.
These bounded tests do not establish a ceiling for every drawing or window size.

Repeated native-dialog tests open eight popups in each of three processes,
switching all three formats and expanding/collapsing Advanced. After three
warm-up opens, the final popup retained at most
**0.04 MiB RSS** and
**0.020 MiB active heap allocations**.
All samples remain in the raw report, including startup and first-open costs.
The final build also passes the 5 MiB gate measured from the first open; its
maximum RSS increase on that comparison is
**0.11 MiB**.
Median native-dialog process peak (kernel high-water RSS) was
**84.83 → 75.16 MiB**.
There is no claim of a large reduction in steady editor RAM.

## Verification and storage

- `make check`: 20 core checks, native UI scenarios, and 19 bridge/CLI checks.
- `GDK_SCALE=2 make test-ui`: dialog fit/focus checks at high DPI. Normal-scale
  checks ran on the actual 1.25× compositor desktop. Tests cover SVG, PNG, text,
  Advanced expanded/collapsed, and a constrained 420 × 300 window. All three
  action buttons remain visible and focusable; hidden image-mode text is cleared.
- `make check-sanitize`: address/undefined/float-cast checks include the native
  dialog scenarios; model tests also run with leak detection enabled. Full
  GTK/Pango checks retain system font caches and run with leak detection disabled.
- Clang analysis of the changed UI module: no diagnostics.
- No packages, fonts, assets, persistent processes, or runtime dependencies added.

Stripped executable: **171,304 → 171,368 bytes**. Projected installed
file payload, including guides: **215,554 bytes** (about 211 KiB).
The development folder currently occupies about **12.7 MiB** of
file contents, including **12.3 MiB** of build/test binaries, logs,
and preserved baselines. These artifacts are separate from installation.
The installed executable is still the earlier 128,744-byte version; this pass
updates `build/sidesketch` and `build/sidesketch-release` only. The already-open
window must be reopened with the updated build to use the dialog fix.

## Reproduction and raw data

```sh
make check
GDK_SCALE=2 make test-ui
make check-sanitize
python3 tests/usage_resources.py DRAWING --output build/usage-after.json
make build/test-dialog-resources build/test-font-resources
python3 tests/dialog_resources.py DRAWING --output build/dialog-after.json
build/test-font-resources DRAWING
```

The scripts copy DRAWING into temporary storage before opening or editing it.
`build/usage-before.json` and `build/usage-after.json` contain all phase samples;
`build/dialog-before.json` and `build/dialog-after.json` contain all popup samples.
`build/font-resources.log` records the allocator diagnostic. Combined raw data:
`build/lean-resource-comparison.json`. Logs: `build/lean-check.log`,
`build/lean-ui-scale2.log`, `build/lean-sanitize.log`, `build/lean-analysis.log`.
The immediate previous binary is `build/sidesketch-lean-before`; source is
preserved in `build/lean-before-source.tar`. Earlier measurements below describe
previous builds and remain historical.

---

# Historical validation — 2026-10-23 (before this follow-up)

The six code-review bugs and the approved drawing/export/bridge improvements are
implemented. Deferred subsystems remain explicit in `issues.md`. The installed
executable remains version 0.1.0; no installation or edit of a live user drawing
was performed. Build outputs are `build/sidesketch` and the stripped
`build/sidesketch-release`.

## Verification

- `make check`: **20 core checks**, native GTK interaction scenarios, and
  **19 real bridge/CLI integration checks** passed sequentially.
- `GDK_SCALE=2 make test-ui`: passed. Only temporary test windows were floated
  and sized; desktop configuration was not edited.
- AddressSanitizer, UndefinedBehaviorSanitizer, and float-cast-overflow checks:
  all 20 core checks and all 19 integration checks passed. Ten model checks
  additionally passed with leak detection enabled. Full Pango/rendering checks
  disable leak detection because the system font libraries retain global caches.
- Clang static analysis: all six source modules checked without remaining
  diagnostics. Normal compiler builds produced no warnings.
- Regression cases cover oversized edit/save atomicity, bad-path Save As,
  revision reuse, connector-only clipboard geometry, multiline text bounds,
  label contrast/overflow, default-style resets, connector labels, undo ordering,
  compact-stream conflicts, pinned pages, malformed options, stale/active sockets,
  preview cleanup, and themed/scoped live exports.
- Streaming PNG output matches a full Cairo reference pixel-for-pixel for opaque
  output; transparent channel round-trips differ by at most one quantization unit.
  Checks span multiple 64-row strips and decode the produced PNG with Cairo.

## Matched memory measurements

Raw current data and gate results: `resource-comparison.json`. The original
executable was preserved before implementation as `build/sidesketch-before`.
Both versions use isolated drawings/settings and the same **1100 × 715 canvas**
inside a 1100 × 800 temporary window, at normal display scale. There are three
idle runs with three samples each, one matched heavy workload per version, and
three independent offline PNG exports per version. High-DPI checks above test
functionality; these RAM figures are for normal scale.

MiB from `/proc/PID/smaps_rollup`; idle values are medians. RSS counts shared
pages in full; PSS apportions them. All recorded samples have zero swap.

| Workload | Before RSS | After RSS | Before PSS | After PSS |
|---|---:|---:|---:|---:|
| Empty editor | 59.13 | 59.11 | 29.38 | 29.63 |
| 1,000 labeled shapes | 69.16 | 66.23 | 39.37 | 36.57 |
| Shapes + 8,000-point stroke | 76.54 | 70.95 | 46.74 | 41.29 |
| After editing | 76.54 | 70.95 | 46.74 | 41.29 |
| After undo/redo | 76.54 | 70.95 | 46.74 | 41.29 |

All matched workloads pass the **+5 MiB steady-memory gate** for RSS plus swap
and PSS plus proportional swap. The idle editor remains below 80 MiB RSS.
Process high-water RSS at every measured heavy-workload phase is below its old
counterpart; the final peak is 76.54 → 70.95 MiB.

The identical **7218 × 3268 PNG** export peaks at a median **112.08 →
24.93 MiB RSS**. Resolution is unchanged. A full opaque bitmap initially
failed the peak-memory gate; the delivered encoder renders 64-row strips and
streams PNG through the already linked zlib library instead. It preserves the
24-megapixel/16,384-pixel limits with at most a 4 MiB strip plus small row and
compression buffers. The default background is now opaque/legible; the measured
PNG file size is 307,865 → 323,824 bytes.

Eight repeated live previews retained **0.00 MiB** beyond their starting
workload, used exactly one preview path, stayed within one megapixel, and left
no preview file after shutdown. Previews have no permanent bitmap cache or
helper process.

## Installed storage and compatibility

The stripped executable is **128,744 → 171,304 bytes**
(+42,560). The projected installation payload
(file contents: executable, absolute-path launcher, command alias, icon, MIME entry,
license, and installed guides) is
**151,835 → 209,670 bytes**, an increase of 57,835 bytes,
below the **256 KiB growth limit**. User drawings, backups, temporary exports,
and development/build artifacts are separate. The direct shared-library list
is identical; no packages, fonts, runtimes, or other assets were added.

Version-1 `.ldv.json` and legacy clipboard input remain readable. Committed edits
write version 2; older editors cannot open version-2 saves. Opening a drawing
alone does not migrate it. Existing storage directories and the legacy command
alias are retained. History/replay remain bounded and in memory; cloud, MCP,
comments, authentication/access controls, full layer UI, and auto-layout are
deferred as recorded in `issues.md`.

## Reproduction

```sh
make check
make check-sanitize
GDK_SCALE=2 make test-ui
SIDESKETCH_TEST_BIN=build/sidesketch-before SIDESKETCH_RESOURCE_REPORT=build/baseline-resources.json python3 tests/resources.py
SIDESKETCH_RESOURCE_REPORT=build/after-resources.json python3 tests/resources.py
python3 tests/compare_resources.py
python3 tests/export_resources.py
python3 tests/preview_resources.py
```

The comparison commands need the preserved original executable. Raw baseline,
after, export, and preview reports are also embedded in `resource-comparison.json`.
Sanitizer binaries and detailed check logs are development artifacts under `build/`.

## Historical validation — 2026-10-19

### SideSketch rename

Renamed the application/header, command, launcher/icon, MIME registration,
bridge socket directory, guides, and source project directory to SideSketch.
The original command is a symlink to the same installed executable. Drawings,
settings, `.ldv.json` files, and legacy clipboard input remain compatible;
existing data/config directories are retained rather than copied or moved.

After the rename: all 13 core checks, all 10 real bridge/CLI integration checks,
and the native UI interaction scenarios passed. The UI check initially failed
because the tiling desktop assigned only 355 pixels of canvas height; it passed
with only its temporary test window floated and sized to 1100×800. No desktop
configuration was edited. Resource figures below are the original measurements;
the rename introduces no additional persistent process or runtime.

### Initial implementation

The installed native app is running with the **Shared ideas** sample. A real
`bridge apply --actor assistant --reveal` added the green **Live bridge** hexagon
to that same native window. The edit was acknowledged, displayed, and autosaved.
The application log was empty after opening and editing the sample.

### Verification

- `make test`: **13 passed**, including atomic failure, stale revisions,
  identifier reuse, undo/redo and history limits, geometry/hit testing,
  connector attachment to all six shape outlines, storage locking and previous
  save recovery, every text wrapper, ASCII/Unicode/Markdown, SVG/PNG output, and
  export allocation limits.
- `make test-ui`: actual GTK widgets and mouse/key handlers passed drawing,
  resizing, attached arrows, protected/unrelated concurrent agent edits,
  multiline label entry, clipboard copy/paste, grouping, shared undo/redo,
  zoom anchoring, file-menu opening, export-preview controls, save failure and
  retry, narrow-window toolbar layout, and native widget rendering.
- The native interaction checks also passed with `GDK_SCALE=2`.
- `python3 tests/integration.py`: **10 passed**, covering real private Unix
  sockets, atomic edits, revisions/document generations, subscription deltas,
  reconnect snapshots, partial UTF-8 frames, malformed and oversized input,
  actual CLI streaming/find/undo/redo, autosave, multiple sessions, and validation.
- AddressSanitizer + UndefinedBehaviorSanitizer: all 13 core checks passed.
  All nine model checks also passed with leak detection enabled. Full rendering
  checks used leak detection disabled because Pango/font libraries keep global
  caches; no address/undefined-behavior failures were reported.
- Installed executable/version and desktop entry validated. The launcher uses
  an absolute executable path with `Terminal=false`. A custom `*.ldv.json` MIME
  registration is installed without replacing generic JSON associations.
- Offline native CLI exports of the example were verified for SVG, PNG, and
  Markdown-fenced text. Example artifacts were written under `/tmp`.

Checks used temporary drawing/configuration directories. The existing terminal
LazyDraw project, drawings, and configuration were not modified by implementation.

### Measured resources

Raw data: `resource-measurements.json`. Reproduce with
`python3 tests/resources.py` (writes the new report under `build/`).

Three independent native runs, each settled for two seconds and sampled three
times through `/proc/PID/smaps_rollup`. The bridge was enabled. GTK requested a
1280×800 window; the current tiling desktop assigned a **764×749 canvas**, which
is the actual measured geometry. These are normal-display measurements, not an
exact 1280×800 or high-DPI RAM benchmark.

| Workload | RSS | PSS |
|---|---:|---:|
| Empty editor, three-run range | 55.33–55.41 MiB | 27.66–27.80 MiB |
| 1,000 labeled shapes | 65.38 MiB | 37.77 MiB |
| 1,000 shapes + 8,000-point stroke | 73.73 MiB | 46.12 MiB |

The open eight-object example separately measured **56.11 MiB RSS / 28.70 MiB
PSS**. RSS includes shared library pages in full; PSS apportions shared pages.
The measured empty editor is above the 50 MiB stretch goal and below the agreed
**80 MiB idle ceiling**. Larger windows, scaling, dialogs, drawings, exports,
undo history, and connected clients can increase working memory.

The temporary native command client peaked at **31.72 MiB RSS**. It exits after
commands and does not initialize GTK or open a window. Shared-library mappings
are still counted in that RSS, so adding editor and client RSS double-counts
shared pages. `watch` stays alive only while explicitly running.

Buffered socket round trips, including request/reply serialization and the test
client's parsing: 1,000-object creation **48.4 ms**; adding the long stroke
**106.5 ms**; editing with the full scene present **111.8 ms**. These are transaction
measurements, not a frame-rate guarantee. The benchmark client uses buffered
reads to avoid measuring one system call per response byte.

### Storage and behavior limits

The stripped executable is about **126 KiB**. Executable, launcher, icon, MIME
definition, license, and installed guides together occupy about **145 kB**, plus
this small report. The entire source/test/build project occupies about **1.9 MB**
of file contents (roughly 2 MiB of allocated disk space). Shared dependencies
were already installed; no packages or runtimes were downloaded or copied.
Saved drawings, their one previous-save backup, and desktop-managed caches are
separate from program files. Temporary sanitizer binaries were removed.

This is the first local release: text export approximates curves; erasing removes
whole objects/strokes; connector routing is straight or a simple elbow; legacy
character-drawing import, rotation, embedded images, cloud features, and advanced
layers are outside this release. Very large snapshots must fit the bridge's
8 MiB output queue. Undo is shared chronological history, not per-author history.

The renderer redraws on changes and samples only the visible grid. No permanent
render loop, hidden AI process, secondary editor, or separate bridge server runs.
Normal close removes the live socket and exits the application process.

## Text rendering fixes — 2026-10-26

The renderer creates Pango layouts at an identity Cairo transform, restoring the
view/export transform for drawing. A six-line 17-point label previously measured
111 canvas units high at 50% zoom, 195 at 100%, and 364 at 200%. Layout metrics,
line breaks, baselines, effective font sizes, and overflow flags now stay fixed
from 10% to 800%, including fractional zoom and surface device scales 1 and 2.

Connector captions follow the midpoint of the resolved straight/elbow path,
offset eight canvas units from its local segment. Bounds and hit tests include
the caption. Standalone text editing preserves custom widths and measures the
required height without fitting to the previous height first. No file-format,
MCP-schema, dependency, or runtime-process changes were introduced.

Validation: 24 unit tests; native UI scenarios at GDK scales 1 and 2; 19 bridge
integration tests; 13 MCP tests; AddressSanitizer/UndefinedBehaviorSanitizer unit,
UI, integration, and MCP runs. Unit coverage includes connector movement,
detachment, reversed paths, undo, note edits and save/reload, and stable layout
across zoom. Scaled PNGs are compared with a layout created before scaling; pixel
differences relative to text coverage were 0.26% at 1×, 0.11% at 2×, and 0% at
approximately 0.245×. PNG and SVG exports of the real drawing were also checked.

One repeated-use run on an isolated copy of the current 26-object drawing passed
the existing 5 MiB post-warm-up retention gate: 3.83 MiB RSS and 3.84 MiB PSS
after five zoom/edit/undo/preview/export cycles. This is a bounded workload, not
a general memory ceiling. The headless font probe settled at 23.10 MiB active
allocations on rounds two and three (previous renderer: 22.99 then 23.33 MiB).
Font-cache flushing remains diagnostic only and is absent from the application.

Logs and raw measurements: `build/zoom-unit.log`, `build/zoom-ui*.log`,
`build/zoom-integration.log`, `build/zoom-mcp.log`, `build/zoom-sanitize-*.log`,
`build/zoom-usage-after.json`, and `build/zoom-font-before.log` /
`build/zoom-font-after.log`. Visual checks used temporary copies of the drawing.

## SideSketch skill — 2026-10-27

Added the portable `skills/sidesketch` entry skill with diagram, wireframe, and
native-connection guides plus Codex metadata enabling implicit invocation. The
source is linked into `~/.codex/skills/sidesketch`; no other agent installation
or MCP configuration was changed. Figma composition principles are adapted into
self-contained SideSketch guidance, without Figma tool dependencies.

The skill creator's `quick_validate.py` passed with the system Python (the default
Python environment lacks PyYAML). Relative reference links and JSON examples
were checked. Codex app-server `skills/list` with `forceReload:true` discovered
one enabled user-scoped `sidesketch` skill from both the home directory and this
checkout, with no discovery errors. Trigger wording was reviewed for requests
to use SideSketch, draw there, and tidy a canvas, and for the source/build/setup
exclusions; automatic selection by a future model is not guaranteed by this
structural check. Explicit `$sidesketch` invocation is also supported.

Functional checks followed the guides using the installed native CLI in isolated
temporary data/settings directories. A seven-object pipeline and fourteen-object
project form opened in separate, mapped native windows, remained editable, and
saved without errors. Their overview images were reviewed; inspection found no
overflow warnings or unintended font shrinking. An existing pipeline label was
edited without changing its other objects or viewport. Moving the email recipe
as a flat group moved all three members together, then restored their positions.

The initial test exposed command-runner cleanup of child processes. The CLI
startup example now uses `subprocess.run(..., start_new_session=True)` for
`create_canvas`; subsequent discovery and desktop window inspection confirmed
both editors remained mapped after the launching command returned. In this host,
MCP discovery still returned no canvases while native CLI discovery found both;
the documented CLI fallback worked without changing persistent configuration.

Validation artifacts are under `/tmp/sidesketch-skill-check-6fsm6v5l`, with the
persistent-window run under `persistent-check`. Test drawings/settings are
isolated there; existing user drawing files and settings were not changed. No
application source, binary, dependencies, or drawing format changed in this task.

## GTK4 review regressions — 2026-11-15

The native UI suite exercises delayed clipboard completion during modal edits,
dragging, panning and Play for native data, text streams and the async text
fallback. It checks selection, history, cancellation and subsequent paste/undo.
Typography and paint dialogs retain target IDs/revisions; selection changes
cannot retarget Apply. Changed/deleted targets reject the whole edit and retain
the draft. The suite also closes a fullscreen window with Screens open, treating
GDK warnings as failures. HTML cancellation tests atomically publish their helper
PID before announcing readiness.

`tests/navigation_ui.c` records actual `gsk_renderer`, `toolkit`, and
`draw_callback_role` on each stage. `tests/test_eval_gtk4.py` checks missing labels,
renderer fallback and historical validation alongside camera/cleanup regressions.
Fresh evaluations reject a different renderer than requested, even in diagnostic
`--no-strict` mode. Old reports lacking all three labels can only bypass this
check with the explicit offline `--validate PATH --allow-legacy-metadata` option;
this does not confirm which backend ran historically.

GTK4 `draw_p95_ms` records Cairo commands; GTK3 paints immediately in its callback.
Use process CPU and presentation timing for cross-toolkit comparisons. State
whether CPU covers active stages or the whole process, and whether memory peaks
are cohort medians or maximum individual runs. Keep process and graphics memory
separate.

## Draft Save Promotion — 2026-11-15

App-created internal drafts (`untitled-<uuid>.ldv.json`) now write a sibling
atomic `<path>.draft` ownership marker (`version: 1`,
`kind: "sidesketch-internal-draft"`, `document_id`, `filename`). The first
**Save As** to a different location retains the original lock across `doc_save_as`,
removes the verified draft, matching `.bak`, and `.draft` marker only after
durable destination write succeeds, forgets the promoted draft from Home/recents
without populating `removed_recent_paths`, and leaves **Save As** on named files,
**Duplicate…**, same-path saves, unmarked legacy files, symlinks, hardlinks,
and replaced files intact. Cleanup failures leave the destination active with
`"Drawing saved; the previous draft could not be removed."`.

Verified sequentially after focused cleanup-claim and non-blocking FIFO hardening on `fix/draft-save-promotion`:

- `make check-headless`: 58 core, 9 visual, 10 IO (`/io/draft-ownership-and-promotion`, `/io/draft-fifo-nonblocking`, `/io/draft-replacement-during-cleanup`), 6 stress-fixture, 3 MCP protocol, 8 discovery, and 12 HTML compiler/native tests passed.
- `python3 tests/run-ui.py`: native interactions passed (`CP3`–`CP7`, including `CP7 draft save promotion and preservation`).
- `python3 tests/integration.py`: 27 bridge/Home tests passed.
- `python3 tests/recovery.py`: 3 recovery tests passed (named recovery preserves `.bak` without creating `.draft`; damaged internal draft recovery preserves `.draft`).
- `python3 tests/saved_open.py`: `test_02`–`test_06` (including `test_06_draft_ownership_markers_and_saved_isolation`) passed; `test_01_preserve_file_and_reuse_live_state` hit a tiled-desktop viewport mismatch (`776x748` vs `1536x766`) when opening two windows on the live workspace. Focused `SavedOpenTests.test_06_draft_ownership_markers_and_saved_isolation` passed cleanly.
- Sanitizer checks (`-fsanitize=address,undefined,float-cast-overflow`, `GSK_RENDERER=cairo`): `test-io-sanitize` (`detect_leaks=1`, 10/10), `test-ui-sanitize` (`CP3`–`CP7`), and `sidesketch-sanitize` on `recovery.py` (3/3), `integration.py` (27/27), and focused `SavedOpenTests.test_06_draft_ownership_markers_and_saved_isolation` passed.

### Codex follow-up to `9bb0cd7`: same-ID identity and rollback recovery

Cleanup now retains the initial marker/draft/matching-backup descriptors and
requires the claimed entries to match those held inodes, sizes, and mtimes.
Same-ID atomic replacements and in-place changes fail safely. The cleanup uses
one exit path to close verification descriptors and restore remaining claims.
Successful removals clear their claim immediately, so partial deletion does not
report an already deleted backup as recoverable.

Failed restoration preserves the original basename in
`.sidesketch-claim-<uuid>--<original filename>.held`, reports every failed
original-to-recovery mapping in `GError`, and displays those details in a
nonfatal dialog while keeping the destination saved/active. Claim-name lengths
are checked before the first rename; no drawing or public MCP format changes.

Fresh post-edit evidence: `build/draft-repair-evidence/README.md` and
`results.json` record exact commands, environment overrides, exits and logs:

- Warning-free `make -j2 all build/test-ui build/test-io-sanitize build/test-ui-sanitize`.
- `make check-headless`: 58 core, 9 visual, **12 I/O**, 6 stress, 3 protocol, 8 discovery and 12 HTML checks passed.
- `ASAN_OPTIONS=detect_leaks=1 ./build/test-io-sanitize`: **12/12 passed**, including same-ID marker/draft/backup replacements, in-place edits, permission loss after claiming, original-path collisions, partial cleanup, recovery mappings, and long-name preservation.
- `GSK_RENDERER=cairo python3 tests/run-ui.py`: full native suite including CP6/CP7 passed.
- `ASAN_OPTIONS=detect_leaks=0 GSK_RENDERER=cairo SIDESKETCH_UI_TEST_BIN=build/test-ui-sanitize python3 tests/run-ui.py`: full native suite including CP6/CP7 passed.
- `python3 tests/integration.py`: **27/27**; `python3 tests/saved_open.py`: **6/6**; `python3 tests/recovery.py`: **3/3**, all passed.

The first native run reproduced the existing CP6 zero-width allocation
assertion (`ui-initial.log`). The test now waits at most one second for header
allocation, retaining every original assertion. A subsequent **default-renderer**
normal run still failed on the GDK frame-clock warning
`gdk_frame_timings_throttling_hint` / `GDK_FRAME_PREPARING` (`ui.log`, exit 250).
That result is preserved as failed; passing normal/sanitized Cairo runs do not
make the default-renderer gate pass. The cause remains uninvestigated here.
No merge, install, push, release, or new benchmark claim accompanied this repair.
