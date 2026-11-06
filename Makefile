CC ?= cc
PKGS = gtk+-3.0 pangocairo gio-unix-2.0 json-glib-1.0
CPPFLAGS += $(shell pkg-config --cflags $(PKGS)) -Isrc
CFLAGS ?= -Os -g
CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lm
SOURCES = src/main.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/bridge.c src/bridge_client.c src/ui.c src/agent.c src/mcp.c
OBJECTS = $(SOURCES:src/%.c=build/%.o)
all: build/sidesketch build/sidesketch-html
build/%.o: src/%.c src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
build/sidesketch: $(OBJECTS)
	$(CC) $(CFLAGS) $^ $(LDLIBS) -o $@
build/test: tests/test.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/test.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c $(LDLIBS) -o $@
test: build/test build/test-visual build/test-io
	./build/test
	./build/test-visual
	./build/test-io
build/test-ui: tests/ui.c src/agent.c src/bridge_client.c src/ui.c src/bridge.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/ui.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/agent.c src/bridge_client.c $(LDLIBS) -o $@
test-ui: build/test-ui
	python3 tests/run-ui.py
build/test-dialog-resources: tests/dialog_resources.c $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/dialog_resources.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/agent.c src/bridge_client.c $(LDLIBS) -o $@
build/test-font-resources: tests/font_resources.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/font_resources.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c $(LDLIBS) -ldl -o $@
build/test-large-scene: tests/large_scene.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/large_scene.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c $(LDLIBS) -o $@
build/test-fullscreen: tests/fullscreen.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/fullscreen.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c $(LDLIBS) -o $@
build/test-fullscreen-ui: tests/fullscreen_ui.c $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/fullscreen_ui.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/agent.c src/bridge_client.c $(LDLIBS) -o $@
build/test-navigation-ui: tests/navigation_ui.c $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/navigation_ui.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/agent.c src/bridge_client.c $(LDLIBS) -o $@
# Experimental binaries only: never installed by `make install`.
build/sidesketch-stress20k: $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DLD_MAX_OBJECTS=20000 $(SOURCES) $(LDLIBS) -o $@
build/test-navigation-stress20k: tests/navigation_ui.c $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DLD_MAX_OBJECTS=20000 tests/navigation_ui.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/agent.c src/bridge_client.c $(LDLIBS) -o $@
build/test-stress20k: tests/test.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DLD_MAX_OBJECTS=20000 tests/test.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c $(LDLIBS) -o $@
SANITIZERS = -O1 -g -fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer
build/test-sanitize: tests/test.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SANITIZERS) tests/test.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c $(LDLIBS) -o $@
build/sidesketch-sanitize: $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SANITIZERS) $(SOURCES) $(LDLIBS) -o $@
build/test-ui-sanitize: tests/ui.c $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SANITIZERS) tests/ui.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/agent.c src/bridge_client.c $(LDLIBS) -o $@
check-sanitize: build/test-visual-sanitize build/sidesketch-html-sanitize build/test-sanitize build/sidesketch-sanitize build/test-ui-sanitize
	ASAN_OPTIONS=detect_leaks=1 ./build/test-visual-sanitize
	ASAN_OPTIONS=detect_leaks=1 ./build/test-sanitize
	ASAN_OPTIONS=detect_leaks=1 ./build/test-sanitize -p /model
	ASAN_OPTIONS=detect_leaks=0 SIDESKETCH_UI_TEST_BIN=build/test-ui-sanitize python3 tests/run-ui.py
	ASAN_OPTIONS=detect_leaks=0 SIDESKETCH_TEST_BIN=build/sidesketch-sanitize python3 tests/integration.py
	ASAN_OPTIONS=detect_leaks=0 SIDESKETCH_TEST_BIN=build/sidesketch-sanitize python3 tests/mcp.py
	ASAN_OPTIONS=detect_leaks=1 SIDESKETCH_TEST_BIN=build/sidesketch-sanitize python3 tests/mcp.py ProtocolTests
	ASAN_OPTIONS=detect_leaks=0 SIDESKETCH_TEST_BIN=build/sidesketch-sanitize SIDESKETCH_HTML_HELPER=build/sidesketch-html-sanitize python3 tests/html.py
	ASAN_OPTIONS=detect_leaks=1 SIDESKETCH_HTML_HELPER=build/sidesketch-html-sanitize python3 tests/html.py CompilerTests.test_flex_geometry_and_hidden_gaps CompilerTests.test_cascade_inheritance_whitespace_and_stable_ids Native2Tests
check: all
	python3 tests/stress_fixtures.py
	$(MAKE) test
	$(MAKE) test-ui
	python3 tests/integration.py
	python3 tests/mcp.py
	python3 tests/html.py
install: build/sidesketch build/sidesketch-html
	install -Dm755 build/sidesketch $(HOME)/.local/bin/sidesketch
	strip $(HOME)/.local/bin/sidesketch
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
.PHONY: all test test-ui check check-sanitize install clean

HTML_PKGS = libxml-2.0 json-glib-1.0 pangocairo
build/sidesketch-html: src/html_compile.c src/svg.c src/svg.h src/text.c src/visual.c src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(shell pkg-config --cflags $(HTML_PKGS)) src/html_compile.c src/svg.c src/text.c src/visual.c $(shell pkg-config --libs $(HTML_PKGS)) -lm -o $@

build/sidesketch-html-sanitize: src/html_compile.c src/svg.c src/svg.h src/text.c src/visual.c src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(SANITIZERS) $(shell pkg-config --cflags $(HTML_PKGS)) src/html_compile.c src/svg.c src/text.c src/visual.c $(shell pkg-config --libs $(HTML_PKGS)) -lm -o $@

build/test-html-resource: tests/html_resource_ui.c $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/html_resource_ui.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/agent.c src/bridge_client.c $(LDLIBS) -o $@
build/test-html-resource20k: tests/html_resource_ui.c $(SOURCES) src/ld.h src/html_bridge.inc src/text.h src/visual.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DLD_MAX_OBJECTS=20000 tests/html_resource_ui.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/agent.c src/bridge_client.c $(LDLIBS) -o $@

build/test-visual: tests/visual.c src/visual.c src/visual.h src/svg.c src/svg.h
	@mkdir -p build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags $(HTML_PKGS)) tests/visual.c src/svg.c src/visual.c $(shell pkg-config --libs $(HTML_PKGS)) -lm -o $@
build/test-visual-sanitize: tests/visual.c src/visual.c src/visual.h src/svg.c src/svg.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(SANITIZERS) -Isrc $(shell pkg-config --cflags $(HTML_PKGS)) tests/visual.c src/svg.c src/visual.c $(shell pkg-config --libs $(HTML_PKGS)) -lm -o $@

build/test-io: tests/io.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c src/ld.h src/file_io.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSIDESKETCH_TEST_IO tests/io.c src/file_io.c src/document_io.c src/model.c src/html_page.c src/scene.c src/render.c src/text.c src/visual.c src/export.c $(LDLIBS) -o $@
