# SideSketch repository audit — 2026-11-07

Audited snapshot: **0.5.3, `d807d37`, branch `feat/local-mcp`**.

## Assessment

SideSketch is a capable Linux desktop beta with sound engineering foundations,
substantial tests, and increasing maintenance debt. Two reproduced data-safety
defects should be fixed before calling it a stable public release. A wholesale
rewrite is not justified by the evidence. Fix persistence/export safety first,
then strengthen regression gates and extract the most coupled modules.

This is a repository-wide review, not a certification that every execution path
is defect-free. All **90 tracked files** are inventoried below. All **14 production
C translation units**, including their headers and the included HTML bridge,
received Clang static analysis. Manual review concentrated on persistence,
exports, parsing, process/transport boundaries, ownership, navigation and build
contracts. Optional benchmark programs and every possible UI interaction were
not executed. No user drawing was opened or modified.

## Remediation progress

The findings and source references below describe the original **0.5.3** snapshot;
they are retained as historical evidence. The **0.5.4** fixes are:

- **A1–A4 addressed** in `72df164`: shared file identity checks and pinned
  destinations, exclusive temporary files, backups for formats 1–4, file and
  directory synchronization, and shared recovery retaining dirty content on
  failed writes. Recovery snapshots preserve the validated backup on retries.
- **A5 addressed** in `c3a32ec`: extracted client transport uses one call deadline,
  one-second peer probes and explicit incomplete-discovery errors. Targeted
  ownership checks can reuse a known canvas despite unrelated stalled peers.
- **A6 addressed** in the 0.5.4 regression/build stage: normal and sanitizer gates
  include saved opening, recovery and discovery; host smoke checks require the
  catalog's tool names; headless Linux CI is added. Navigation tests wait for
  settled frames, and pointer-converted coordinates use appropriate comparisons.
- **A7 reduced, still open as maintenance debt**: `file_io.c`, `document_io.c` and
  `bridge_client.c` establish I/O, recovery and transport boundaries. The bridge
  server shrinks from 2,365 to about 1,370 lines. UI/navigation, clipboard and
  dispatch extraction remain future incremental work; no wholesale rewrite.
  The 0.5.5 follow-up also extracts camera operations and refinement scheduling
  into `navigation.c`. UI input handlers delegate to that module; clipboard,
  export-dialog and command-dispatch responsibilities remain outstanding.
- **A8 addressed**: the two redundant assignments are removed, the loader
  invariant has an explicit guard, and diagnostic/compatibility helpers are
  documented in README rather than purged. Static analysis also prompted clearer
  PNG stream ownership and defensive error/descriptor guards in the new modules.

The Makefile now explicitly enables stack protection, fortification, RELRO and
immediate binding. See [VALIDATION.md](VALIDATION.md) for final regression,
analysis and short resource-comparison evidence and its limits. Adding CI does
not establish a successful hosted run before this branch is pushed.

## Findings, highest priority first

### A1 — High: export can replace its own source through a directory alias

**Confirmed by an isolated reproduction.** The source-file guards compare
`g_canonicalize_filename()` strings, which normalize path spelling but do not
resolve directory symlinks. Two differently spelled paths can therefore name
the same editable file. Exporting via a directory symlink returned success and
replaced the original `.ldv.json` contents with SVG.

References: [CLI guard](src/main.c#L128), [bridge guard](src/bridge.c#L713),
[UI guard](src/ui.c#L1917), [export replacement](src/export.c#L362).
The CLI reproduction establishes the defect; the other entry points repeat the
same guard pattern and need the same regression coverage.

**Action:** centralize source/destination identity checks, resolve existing
paths and destination parents, compare file identities where appropriate, and
cover directory aliases across CLI, UI and bridge exports. Protect the final
write against source replacement; ordinary string comparison is insufficient.

### A2 — High: current formats do not receive refreshed recovery backups

**Confirmed by a probe calling the actual snapshot writer.** Backup creation
succeeded for formats 1 and 2 and was absent for formats 3 and 4. The backup
condition explicitly accepts only versions 1 and 2. Existing old backups can
also become stale after a drawing upgrades to a newer format.

References: [backup condition](src/model.c#L1074),
[documented guarantee](README.md#L134), [legacy persistence test](tests/test.c#L241).
This affects HTML-source/native-2 drawings, not merely an experimental format.

**Action:** align backup acceptance with the supported loader formats and test
successive saves and recovery for all four formats, including HTML metadata,
format upgrades, failed saves, and an existing stale backup.

### A3 — Medium: power-loss durability is weaker than the documentation suggests

**Confirmed implementation gap; power-loss data loss was not reproduced.** The
writer syncs the temporary file and renames it, but does not explicitly sync the
containing directory afterward. The backup uses CONSISTENT without DURABLE.
Atomic replacement avoids partial JSON during normal operation; it does not by
itself establish durable directory-entry updates after sudden power loss.

Reference: [snapshot writer](src/model.c#L1070).
**Action:** define the intended durability guarantee, sync the parent directory
and backup appropriately, propagate failures, and add fault-injection checks.

### A4 — Medium: automatic recovery can hide a failed recovered-file save

**Confirmed unchecked return path; disk-failure scenario not injected.** Normal
startup calls `doc_save()` after loading a backup, then clears the original
startup error regardless of whether that save succeeded. The new save error is
subsequently cleared. Menu Open correctly checks the same operation.

References: [startup recovery](src/ui.c#L3101), [checked menu recovery](src/ui.c#L2039).
**Action:** share the checked recovery routine, preserve the recovered document
as dirty when appropriate, and display the write failure explicitly.

### A5 — Medium: discovery can exceed the advertised opening wait

**Confirmed control-flow risk; no long stall experiment run.** Discovery visits
sessions sequentially, with a five-second socket timeout per session. The
opening deadline starts after initial discovery, and post-readiness discovery
also performs blocking requests. A ten-second startup wait is therefore not an
end-to-end upper bound when other sessions are unresponsive.

References: [transport timeout](src/bridge.c#L1401),
[discovery](src/bridge.c#L2071), [opening deadline](src/bridge.c#L2212).
**Action:** propagate one absolute deadline through discovery/connect/read and
return partial discovery results or explicit timeout information.

### A6 — Medium: regression entry points are incomplete and one smoke test is stale

`make check` and `check-sanitize` omit the new `tests/saved_open.py` suite. A
future maintainer following the main commands can miss regressions in the new
file-opening feature. `tests/client_smoke.py:41` still requires exactly 13 tools;
the current catalog has 17, so that assertion rejects a healthy current adapter.
No continuous-integration configuration is tracked in this snapshot.

References: [check target](Makefile#L74), [smoke assertion](tests/client_smoke.py#L41).
**Action:** define a complete supported regression command, include saved-file
checks, use required tool names rather than stale counts in host smoke checks,
and automate a small Linux build/core/protocol suite. Keep resource benchmarks
optional. UI tests should run sequentially because they share desktop focus;
replace fragile fixed waits with bounded condition waits where practical.

### A7 — Medium maintenance debt: UI and transport have too many responsibilities

Physical source size is **15,572 lines** across 19 source/header/include files;
tests/fixtures occupy **7,729 lines**. These totals include comments and blanks
and do not measure quality. Large measurement JSON files are data, not code.

The main hotspots are `ui.c` (3,367 lines), `bridge.c` (2,365), and `model.c`
(1,845). Examples include `bridge_cli` (~409 lines), `app_run_full` (~338),
`export_dialog` (~214), and `doc_apply_internal` (~209). Counts are approximate
structural metrics, not a formal cyclomatic-complexity score. The UI owns
widgets, persistence orchestration, clipboard, dialogs, navigation and startup.
The bridge combines server dispatch, HTML jobs, client transport, CLI and
window spawning. Test programs directly include implementation `.c` files to
reach internal handlers. This makes state changes and focused testing harder.

**Action:** incrementally extract document I/O/recovery, export/clipboard UI,
camera navigation, bridge client/discovery, and command dispatch behind small
interfaces. Keep the transactional model and shared render path. Add regression
coverage before extraction; avoid splitting files merely to meet a line limit.

### A8 — Low: small dead stores and test-only production helpers

Clang found two unused assignments to `ok` at `src/html_bridge.inc:286` and
`:289`; error reporting still controls the failure path, so these are cleanup,
not demonstrated functional defects. Reference scans identified public helpers
used by tests/benchmarks rather than normal application call sites, including
`export_image`, `scene_cache_warm`, `render_stats`, and cache-byte accessors.
These are useful compatibility/test seams, not evidence of broad dead code.
The CLI is active: it and MCP share `agent_remote` and the tool catalog.

**Action:** remove the redundant assignments during a focused cleanup, document
which helpers are test instrumentation, and remove unused APIs only after
checking their test/compatibility value. No broad dead-code purge is warranted.

## Analyzer warning that is not a confirmed defect

Clang reported a possible null `loaded` dereference at `src/model.c:946`.
The preceding object-array checks appear to establish the allocation invariant;
the analyzer treats repeated JSON-GLib type queries independently. Classify this
as an **unconfirmed, likely false-positive warning**, not a proven crash.
An explicit guard would make the invariant easier to verify. It should be
triaged with malformed-document tests before dismissal or escalation.

## Practices that are already good

- The model stages edits atomically, checks revisions, preserves stable IDs and
  connector references, bounds history, and protects concurrent human edits.
- Immutable reference-counted strings/visuals and GBytes snapshots reduce copies
  and make background save ownership explicit. Save completion checks document,
  generation, path and revision before marking the live document clean.
- Raster memory, history, request sizes, queued output, clients, document bytes,
  SVG paths/commands, HTML source and helper output have explicit bounds.
  Navigation rendering is incremental and event driven, with full-detail exports.
- HTML uses a separate native helper with bounded I/O and cancellation. The
  parser disables network access, rejects external doctypes/entities, and
  exposes a documented subset rather than claiming full browser compatibility.
- Local sockets use private paths/modes. Actor names are attribution, not
  authentication: this is a trusted same-user local interface, not a remote
  multi-user service. No remote security guarantee is established here.
- The repository has real model, pixel, native-widget, protocol, integration,
  compatibility and resource tests, plus sanitizer targets and validation notes.
- MIT and adapted-source notices are present, including pinned upstream source
  references. This audit did not independently verify upstream provenance or
  provide a legal compliance opinion.

## Build, release and performance status

The installed version is 0.5.3. The main executable is 324,752 bytes and the
HTML helper 77,480 bytes; dynamic libraries and documentation are additional.
Installed binaries have PIE, a non-executable stack and GNU_RELRO. BIND_NOW was
not observed; hardening flags are not explicitly standardized by the Makefile.
Consider consistent compiler warnings/link hardening and a documented dependency
baseline as release work, without treating missing flags as a proven exploit.
The application is intentionally Linux/GTK-specific (`/proc`, Unix sockets,
mmap and desktop tooling); cross-platform support was not tested or promised.

Current 0.5.3 evidence already records 49 core, 9 visual, native UI and 22
integration checks, including one 10k-object overview with 3,150,724 raster bytes.
That cache number is not total RAM. Older committed benchmark JSON files are
historical measurements, not a current CPU/fan/maximum-RAM guarantee. No new
stress matrix or runtime performance sweep was run for this audit. No tracked
release tags were present at the audited snapshot.

## Coverage and limitations

Fresh checks: all 14 production C translation units analyzed with Clang, no
analysis timeout; 24 Python files parsed; 9 tracked JSON files parsed; desktop
MIME XML and icon SVG parsed; local Markdown targets checked with none missing;
function/reference inventories generated; two isolated data-safety probes run.
Analyzer findings: two dead stores and the unconfirmed loader warning described
above. No production memory-ownership defect was confirmed by this analyzer run;
that does not prove memory safety.

Raw evidence is under ignored `build/audit/`: inventory, analyzer logs/summary,
function metrics/reference candidates, local-link checks, reproduction results
and the small storage probe. Runtime regression suites are previous evidence
from the same code revision, not freshly rerun audit results. There was no new
fuzzing, sanitizer sweep, external dependency/CVE database scan, power-failure
lab, cross-platform test, exhaustive design review or external Figma paste test.
These are explicit limits, not silently passed checks.

## Recommended order

1. Fix A1/A2 and add isolated regression tests before the next stable-release claim.
2. Fix recovery reporting and durability, then centralize file identity/I/O rules.
3. Repair regression commands and host smoke checks; add small automated gates.
4. Refactor UI/bridge responsibilities in small verified commits.
5. Revisit CPU/heat and large-scene performance with a separate measured budget.

## Complete tracked-file inventory

Every path below was included in repository inventory/reference checks. The
check column describes the strongest applicable fresh automated check, not a
claim of exhaustive manual review or execution of each optional benchmark.

| Path | Lines | Audit coverage |
|---|---:|---|
| `.gitignore` | 7 | Metadata/license/packaging inventory and reference review |
| `AGENTS.md` | 28 | Documentation/reference scan; local-link check |
| `BRIDGE.md` | 297 | Documentation/reference scan; local-link check |
| `HTML.md` | 190 | Documentation/reference scan; local-link check |
| `LICENSE` | 52 | Metadata/license/packaging inventory and reference review |
| `MCP.md` | 223 | Documentation/reference scan; local-link check |
| `Makefile` | 136 | Build, check, sanitizer and install recipe review |
| `README.md` | 306 | Documentation/reference scan; local-link check |
| `THIRD_PARTY.md` | 36 | Documentation/reference scan; local-link check |
| `VALIDATION.md` | 1527 | Documentation/reference scan; local-link check |
| `examples/native2-showcase.html` | 205 | Metadata/license/packaging inventory and reference review |
| `examples/shared-ideas.ldv.json` | 171 | JSON parse; example/historical-data classification |
| `html-results.json` | 16143 | JSON parse; example/historical-data classification |
| `icon.svg` | 1 | XML parse + packaging reference check |
| `issues.md` | 157 | Documentation/reference scan; local-link check |
| `licenses/NanoSVG-zlib.txt` | 17 | Metadata/license/packaging inventory and reference review |
| `licenses/litehtml-BSD-3-Clause.txt` | 24 | Metadata/license/packaging inventory and reference review |
| `mcp-resource-comparison.json` | 707 | JSON parse; example/historical-data classification |
| `ram-031-results.json` | 5142 | JSON parse; example/historical-data classification |
| `ram-optimization-results.json` | 2363 | JSON parse; example/historical-data classification |
| `resource-comparison.json` | 576 | JSON parse; example/historical-data classification |
| `resource-measurements.json` | 102 | JSON parse; example/historical-data classification |
| `sidesketch.desktop` | 11 | Metadata/license/packaging inventory and reference review |
| `sidesketch.xml` | 2 | XML parse + packaging reference check |
| `skills/sidesketch/SKILL.md` | 117 | Documentation/reference scan; local-link check |
| `skills/sidesketch/agents/openai.yaml` | 6 | Metadata/license/packaging inventory and reference review |
| `skills/sidesketch/references/connection.md` | 163 | Documentation/reference scan; local-link check |
| `skills/sidesketch/references/diagrams.md` | 62 | Documentation/reference scan; local-link check |
| `skills/sidesketch/references/html.md` | 83 | Documentation/reference scan; local-link check |
| `skills/sidesketch/references/wireframes.md` | 81 | Documentation/reference scan; local-link check |
| `src/agent.c` | 1261 | Clang analysis |
| `src/bridge.c` | 2365 | Clang analysis |
| `src/export.c` | 707 | Clang analysis |
| `src/html_bridge.inc` | 482 | Included by analyzed C units |
| `src/html_compile.c` | 910 | Clang analysis |
| `src/html_page.c` | 371 | Clang analysis |
| `src/ld.h` | 281 | Included by analyzed C units |
| `src/main.c` | 156 | Clang analysis |
| `src/mcp.c` | 580 | Clang analysis |
| `src/model.c` | 1845 | Clang analysis |
| `src/render.c` | 631 | Clang analysis |
| `src/scene.c` | 965 | Clang analysis |
| `src/svg.c` | 603 | Clang analysis |
| `src/svg.h` | 4 | Included by analyzed C units |
| `src/text.c` | 22 | Clang analysis |
| `src/text.h` | 7 | Included by analyzed C units |
| `src/ui.c` | 3367 | Clang analysis |
| `src/visual.c` | 975 | Clang analysis |
| `src/visual.h` | 40 | Included by analyzed C units |
| `stress-results.json` | 12918 | JSON parse; example/historical-data classification |
| `tests/client_smoke.py` | 70 | Python AST + reference/entry-point scan |
| `tests/compare_resources.py` | 30 | Python AST + reference/entry-point scan |
| `tests/dialog_resources.c` | 99 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/dialog_resources.py` | 50 | Python AST + reference/entry-point scan |
| `tests/export_resources.py` | 38 | Python AST + reference/entry-point scan |
| `tests/fixtures/html/desktop.html` | 8 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/fixtures/html/larger-page.html` | 8 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/fixtures/html/mobile.html` | 8 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/fixtures/html/native2-heavy.html` | 8 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/font_resources.c` | 59 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/fullscreen.c` | 132 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/fullscreen_ui.c` | 246 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/fullscreen_ui.py` | 65 | Python AST + reference/entry-point scan |
| `tests/helper_compat.py` | 47 | Python AST + reference/entry-point scan |
| `tests/html.py` | 366 | Python AST + reference/entry-point scan |
| `tests/html_navigation.py` | 67 | Python AST + reference/entry-point scan |
| `tests/html_resource_ui.c` | 35 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/html_resources.py` | 337 | Python AST + reference/entry-point scan |
| `tests/integration.py` | 378 | Python AST + reference/entry-point scan |
| `tests/large_scene.c` | 94 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/large_scene_ui.py` | 77 | Python AST + reference/entry-point scan |
| `tests/mcp.py` | 272 | Python AST + reference/entry-point scan |
| `tests/mcp_resources.py` | 52 | Python AST + reference/entry-point scan |
| `tests/navigation_ui.c` | 393 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/preview_resources.py` | 39 | Python AST + reference/entry-point scan |
| `tests/process_memory.py` | 109 | Python AST + reference/entry-point scan |
| `tests/prototype.c` | 51 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/resources.py` | 51 | Python AST + reference/entry-point scan |
| `tests/run-ui.py` | 30 | Python AST + reference/entry-point scan |
| `tests/saved_open.py` | 257 | Python AST + reference/entry-point scan |
| `tests/stress.py` | 466 | Python AST + reference/entry-point scan |
| `tests/stress_fixtures.py` | 63 | Python AST + reference/entry-point scan |
| `tests/test.c` | 2162 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/ui.c` | 1062 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/usage_resources.py` | 95 | Python AST + reference/entry-point scan |
| `tests/visual.c` | 301 | Fixture/harness inventory; build/reference scan; not all executed |
| `tests/visual_navigation.py` | 47 | Python AST + reference/entry-point scan |
| `tests/visual_rich_navigation.py` | 24 | Python AST + reference/entry-point scan |
| `tests/window.py` | 33 | Python AST + reference/entry-point scan |
| `visual-results.json` | 20160 | JSON parse; example/historical-data classification |
