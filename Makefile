CC ?= cc
PKGS = gtk4 pangocairo gio-unix-2.0 json-glib-1.0
HTML_PKGS = libxml-2.0 json-glib-1.0 pangocairo
CPPFLAGS += $(shell pkg-config --cflags $(PKGS)) -Isrc
CFLAGS ?= -Os -g
HARDENING_CFLAGS ?= -fstack-protector-strong -D_FORTIFY_SOURCE=2
HARDENING_LDFLAGS ?= -Wl,-z,relro,-z,now
CFLAGS += -std=c23 -D_GNU_SOURCE -Wall -Wextra -Wformat=2 -Wno-unused-parameter $(HARDENING_CFLAGS)
LDFLAGS += $(HARDENING_LDFLAGS)
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lz -lm
CORE_SOURCES = src/file_io.c src/document_io.c src/model.c src/frames.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c
GUI_SOURCES = src/navigation.c src/navigator.c src/frame_ui.c src/prototype.c src/ui_shell.c src/ui_inspector.c src/ui_start.c src/ui_theme.c
AGENT_SOURCES = src/agent.c src/bridge_client.c
SOURCES = src/main.c $(CORE_SOURCES) src/bridge.c src/ui.c $(GUI_SOURCES) $(AGENT_SOURCES) src/mcp.c
NATIVE_HEADERS = src/ld.h src/ui_internal.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h src/bench_route.h
HTML_SOURCES = src/html_compile.c src/svg.c src/text.c src/visual.c
HTML_HEADERS = src/svg.h src/text.h src/visual.h
HTML_FLAGS = $(shell pkg-config --cflags $(HTML_PKGS))
HTML_LIBS = $(shell pkg-config --libs $(HTML_PKGS)) -lm
VIEWER_PKGS = wayland-client wayland-cursor xkbcommon pangocairo gio-unix-2.0 json-glib-1.0
VIEWER_FLAGS = $(shell pkg-config --cflags $(VIEWER_PKGS)) -Isrc -Ibuild -DSIDESKETCH_NO_GTK
VIEWER_LIBS = $(shell pkg-config --libs $(VIEWER_PKGS)) -lz -lm
VIEWER_SOURCES = src/viewer.c $(CORE_SOURCES) src/bridge.c src/agent.c
WP_DIR = $(shell pkg-config --variable=pkgdatadir wayland-protocols)
XDG_SHELL_XML = $(WP_DIR)/stable/xdg-shell/xdg-shell.xml
FRAC_SCALE_XML = $(WP_DIR)/staging/fractional-scale/fractional-scale-v1.xml
VIEWPORTER_XML = $(WP_DIR)/stable/viewporter/viewporter.xml
VIEWER_PROTO_H = build/xdg-shell-client-protocol.h build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h
VIEWER_PROTO_C = build/xdg-shell-protocol.c build/fractional-scale-v1-protocol.c build/viewporter-protocol.c
GTK4_PKGS = gtk4 pangocairo gio-unix-2.0 json-glib-1.0
GTK4_FLAGS = $(shell pkg-config --cflags $(GTK4_PKGS)) -Isrc
GTK4_LIBS = $(shell pkg-config --libs $(GTK4_PKGS)) -lz -lm
OBJECTS = $(SOURCES:src/%.c=build/%.o)
SANITIZERS = -O1 -g -fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer

all: build/sidesketch build/sidesketch-html build/sidesketch-viewer
build/%.o: src/%.c Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@
-include $(OBJECTS:.o=.d)
build/sidesketch: $(OBJECTS)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@
build/sidesketch-html: $(HTML_SOURCES) $(HTML_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) $(HTML_FLAGS) $(HTML_SOURCES) $(HTML_LIBS) -o $@
build/xdg-shell-client-protocol.h: Makefile
	@mkdir -p build
	wayland-scanner client-header $(XDG_SHELL_XML) $@
build/xdg-shell-protocol.c: Makefile
	@mkdir -p build
	wayland-scanner private-code $(XDG_SHELL_XML) $@
build/fractional-scale-v1-client-protocol.h: Makefile
	@mkdir -p build
	wayland-scanner client-header $(FRAC_SCALE_XML) $@
build/fractional-scale-v1-protocol.c: Makefile
	@mkdir -p build
	wayland-scanner private-code $(FRAC_SCALE_XML) $@
build/viewporter-client-protocol.h: Makefile
	@mkdir -p build
	wayland-scanner client-header $(VIEWPORTER_XML) $@
build/viewporter-protocol.c: Makefile
	@mkdir -p build
	wayland-scanner private-code $(VIEWPORTER_XML) $@
build/sidesketch-viewer: $(VIEWER_SOURCES) $(VIEWER_PROTO_H) $(VIEWER_PROTO_C) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) $(VIEWER_FLAGS) $(VIEWER_SOURCES) $(VIEWER_PROTO_C) $(VIEWER_LIBS) -o $@

build/test: tests/test.c $(CORE_SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(LDLIBS) -o $@
build/test-io: tests/io.c $(CORE_SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -DSIDESKETCH_TEST_IO $< $(CORE_SOURCES) $(LDLIBS) -o $@
build/test-visual: tests/visual.c src/visual.c src/svg.c $(HTML_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) -Isrc $(HTML_FLAGS) $< src/svg.c src/visual.c $(HTML_LIBS) -o $@
build/test-ui: tests/ui.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
test: build/test build/test-visual build/test-io
	./build/test
	./build/test-visual
	./build/test-io
test-ui: build/test-ui
	python3 tests/run-ui.py

# Optional resource tools, isolated from normal and sanitizer regression gates.
build/test-prototype-resources: tests/prototype_resources.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/test-prototype-resources20k: tests/prototype_resources.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -DLD_MAX_OBJECTS=20000 $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/test-dialog-resources: tests/dialog_resources.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/test-font-resources: tests/font_resources.c $(CORE_SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(LDLIBS) -ldl -o $@
build/test-large-scene: tests/large_scene.c $(CORE_SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(LDLIBS) -o $@
build/test-fullscreen: tests/fullscreen.c $(CORE_SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(LDLIBS) -o $@
build/test-fullscreen-ui: tests/fullscreen_ui.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/test-navigation-ui: tests/navigation_ui.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/test-html-resource: tests/html_resource_ui.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/sidesketch-viewer4: src/viewer4.c $(CORE_SOURCES) src/ld.h src/bench_route.h src/file_io.h src/text.h src/visual.h Makefile
	@mkdir -p build
	$(CC) $(GTK4_FLAGS) $(CFLAGS) $(LDFLAGS) $< $(CORE_SOURCES) $(GTK4_LIBS) -o $@
build/sidesketch-viewer4-sanitize: src/viewer4.c $(CORE_SOURCES) src/ld.h src/bench_route.h src/file_io.h src/text.h src/visual.h Makefile
	@mkdir -p build
	$(CC) $(GTK4_FLAGS) $(CFLAGS) $(LDFLAGS) $(SANITIZERS) $< $(CORE_SOURCES) $(GTK4_LIBS) -o $@

# Experimental 20k binaries are never installed.
build/sidesketch-stress20k: $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -DLD_MAX_OBJECTS=20000 $(SOURCES) $(LDLIBS) -o $@
build/test-navigation-stress20k: tests/navigation_ui.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -DLD_MAX_OBJECTS=20000 $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/test-html-resource20k: tests/html_resource_ui.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -DLD_MAX_OBJECTS=20000 $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/test-stress20k: tests/test.c $(CORE_SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -DLD_MAX_OBJECTS=20000 $< $(CORE_SOURCES) $(LDLIBS) -o $@

build/test-sanitize: tests/test.c $(CORE_SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(SANITIZERS) $< $(CORE_SOURCES) $(LDLIBS) -o $@
build/test-io-sanitize: tests/io.c $(CORE_SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(SANITIZERS) -DSIDESKETCH_TEST_IO $< $(CORE_SOURCES) $(LDLIBS) -o $@
build/test-visual-sanitize: tests/visual.c src/visual.c src/svg.c $(HTML_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) $(SANITIZERS) -Isrc $(HTML_FLAGS) $< src/svg.c src/visual.c $(HTML_LIBS) -o $@
build/sidesketch-sanitize: $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(SANITIZERS) $(SOURCES) $(LDLIBS) -o $@
build/test-ui-sanitize: tests/ui.c $(SOURCES) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(SANITIZERS) $< $(CORE_SOURCES) $(GUI_SOURCES) $(AGENT_SOURCES) $(LDLIBS) -o $@
build/sidesketch-html-sanitize: $(HTML_SOURCES) $(HTML_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) $(SANITIZERS) $(HTML_FLAGS) $(HTML_SOURCES) $(HTML_LIBS) -o $@
build/sidesketch-viewer-sanitize: $(VIEWER_SOURCES) $(VIEWER_PROTO_H) $(VIEWER_PROTO_C) $(NATIVE_HEADERS) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) $(SANITIZERS) $(VIEWER_FLAGS) $(VIEWER_SOURCES) $(VIEWER_PROTO_C) $(VIEWER_LIBS) -o $@

test-viewer: build/sidesketch build/sidesketch-viewer build/sidesketch-html
	python3 tests/viewer_check.py

check-headless: all
	$(MAKE) test
	python3 tests/stress_fixtures.py
	python3 tests/mcp.py ProtocolTests
	python3 tests/discovery.py
	python3 tests/html.py CompilerTests Native2Tests
# These suites share desktop focus: keep the recipes sequential, even with -j.
check: all
	python3 tests/stress_fixtures.py
	$(MAKE) test
	$(MAKE) test-ui
	python3 tests/integration.py
	python3 tests/mcp.py
	python3 tests/html.py
	python3 tests/saved_open.py
	python3 tests/recovery.py
	python3 tests/discovery.py
check-sanitize: build/test-visual-sanitize build/sidesketch-html-sanitize build/test-sanitize build/test-io-sanitize build/sidesketch-sanitize build/test-ui-sanitize
	ASAN_OPTIONS=detect_leaks=1 ./build/test-visual-sanitize
	ASAN_OPTIONS=detect_leaks=1 ./build/test-sanitize
	ASAN_OPTIONS=detect_leaks=1 ./build/test-io-sanitize
	ASAN_OPTIONS=detect_leaks=0 GSK_RENDERER=cairo SIDESKETCH_UI_TEST_BIN=build/test-ui-sanitize python3 tests/run-ui.py
	ASAN_OPTIONS=detect_leaks=0 GSK_RENDERER=cairo SIDESKETCH_TEST_BIN=build/sidesketch-sanitize python3 tests/integration.py
	ASAN_OPTIONS=detect_leaks=0 GSK_RENDERER=cairo SIDESKETCH_TEST_BIN=build/sidesketch-sanitize python3 tests/mcp.py
	ASAN_OPTIONS=detect_leaks=1 GSK_RENDERER=cairo SIDESKETCH_TEST_BIN=build/sidesketch-sanitize python3 tests/mcp.py ProtocolTests
	ASAN_OPTIONS=detect_leaks=0 GSK_RENDERER=cairo SIDESKETCH_TEST_BIN=build/sidesketch-sanitize SIDESKETCH_HTML_HELPER=build/sidesketch-html-sanitize python3 tests/html.py
	ASAN_OPTIONS=detect_leaks=0 GSK_RENDERER=cairo SIDESKETCH_TEST_BIN=build/sidesketch-sanitize SIDESKETCH_HTML_HELPER=build/sidesketch-html-sanitize python3 tests/saved_open.py
	ASAN_OPTIONS=detect_leaks=0 GSK_RENDERER=cairo SIDESKETCH_TEST_BIN=build/sidesketch-sanitize python3 tests/recovery.py
	ASAN_OPTIONS=detect_leaks=1 GSK_RENDERER=cairo SIDESKETCH_TEST_BIN=build/sidesketch-sanitize python3 tests/discovery.py
	ASAN_OPTIONS=detect_leaks=1 SIDESKETCH_HTML_HELPER=build/sidesketch-html-sanitize python3 tests/html.py CompilerTests Native2Tests
check-clients: all
	python3 tests/client_smoke.py

install: build/sidesketch build/sidesketch-html build/sidesketch-viewer
	install -Dm755 build/sidesketch $(HOME)/.local/bin/sidesketch
	strip $(HOME)/.local/bin/sidesketch
	install -Dm755 build/sidesketch-viewer $(HOME)/.local/bin/sidesketch-viewer
	strip $(HOME)/.local/bin/sidesketch-viewer
	install -Dm755 build/sidesketch-html $(HOME)/.local/libexec/sidesketch-html
	strip $(HOME)/.local/libexec/sidesketch-html
	ln -sfn sidesketch $(HOME)/.local/bin/lazydraw-desktop
	install -Dm644 sidesketch.desktop $(HOME)/.local/share/applications/sidesketch.desktop
	install -Dm644 icon.svg $(HOME)/.local/share/icons/hicolor/scalable/apps/sidesketch.svg
	install -Dm644 sidesketch.xml $(HOME)/.local/share/mime/packages/sidesketch.xml
	install -Dm644 THIRD_PARTY.md $(HOME)/.local/share/doc/sidesketch/THIRD_PARTY.md
	install -Dm644 licenses/litehtml-BSD-3-Clause.txt $(HOME)/.local/share/doc/sidesketch/licenses/litehtml-BSD-3-Clause.txt
	install -Dm644 licenses/NanoSVG-zlib.txt $(HOME)/.local/share/doc/sidesketch/licenses/NanoSVG-zlib.txt
	install -Dm644 LICENSE $(HOME)/.local/share/doc/sidesketch/LICENSE
	install -Dm644 README.md $(HOME)/.local/share/doc/sidesketch/README.md
	install -Dm644 BRIDGE.md $(HOME)/.local/share/doc/sidesketch/BRIDGE.md
	install -Dm644 MCP.md $(HOME)/.local/share/doc/sidesketch/MCP.md
	install -Dm644 HTML.md $(HOME)/.local/share/doc/sidesketch/HTML.md
	install -Dm644 PROTOTYPING.md $(HOME)/.local/share/doc/sidesketch/PROTOTYPING.md
	install -Dm644 examples/prototype-demo.ldv.json $(HOME)/.local/share/doc/sidesketch/examples/prototype-demo.ldv.json
	install -Dm644 examples/native2-showcase.html $(HOME)/.local/share/doc/sidesketch/examples/native2-showcase.html
	install -Dm644 visual-results.json $(HOME)/.local/share/doc/sidesketch/visual-results.json
	install -Dm644 VALIDATION.md $(HOME)/.local/share/doc/sidesketch/VALIDATION.md
	install -Dm644 ram-optimization-results.json $(HOME)/.local/share/doc/sidesketch/ram-optimization-results.json
	install -Dm644 ram-031-results.json $(HOME)/.local/share/doc/sidesketch/ram-031-results.json
	install -Dm644 stress-results.json $(HOME)/.local/share/doc/sidesketch/stress-results.json
	install -Dm644 html-results.json $(HOME)/.local/share/doc/sidesketch/html-results.json
	sed -i 's|^Exec=.*|Exec=$(HOME)/.local/bin/sidesketch %f|' $(HOME)/.local/share/applications/sidesketch.desktop
	rm -f $(HOME)/.local/share/applications/lazydraw-desktop.desktop
	rm -f $(HOME)/.local/share/icons/hicolor/scalable/apps/lazydraw-desktop.svg
	rm -f $(HOME)/.local/share/mime/packages/lazydraw-desktop.xml
	update-desktop-database $(HOME)/.local/share/applications
	update-mime-database $(HOME)/.local/share/mime
clean:
	rm -rf build
.PHONY: all test test-ui test-viewer check check-headless check-sanitize check-clients install clean
