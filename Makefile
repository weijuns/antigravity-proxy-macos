# Antigravity-Proxy for macOS
# Requires the Xcode Command Line Tools (clang, codesign, ditto).

VERSION ?= 2.5.0-macos.1
CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -g -fPIC -Wall -Wextra -Wno-unused-parameter
INCLUDES := -Iinclude -Isrc/macos
BUILD := build
DYLIB := $(BUILD)/libantigravity_proxy.dylib
LAUNCHER := $(BUILD)/AntigravityProxyLauncher
APP := $(BUILD)/AntigravityProxy.app
LDFLAGS_DYLIB := -dynamiclib -Wl,-install_name,@rpath/libantigravity_proxy.dylib
LDFLAGS_LAUNCHER := -framework Cocoa -framework Foundation

DYLIB_SOURCES := src/macos/dylib_main.cpp src/macos/hooks/Interpose.cpp
LAUNCHER_SOURCES := src/macos/launcher/Launcher.mm

.PHONY: all dylib launcher app test clean release dist install

all: app

$(BUILD):
	@mkdir -p $(BUILD)

dylib: $(DYLIB)

$(DYLIB): $(DYLIB_SOURCES) $(shell find src/macos include -type f 2>/dev/null)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(LDFLAGS_DYLIB) -o $@ $(DYLIB_SOURCES)
	codesign --force --sign - --timestamp=none $@

launcher: $(LAUNCHER)

$(LAUNCHER): $(LAUNCHER_SOURCES) $(shell find src/macos include -type f 2>/dev/null)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -fobjc-arc -DAGP_VERSION=\"$(VERSION)\" $(INCLUDES) -o $@ $(LAUNCHER_SOURCES) $(LDFLAGS_LAUNCHER)
	codesign --force --sign - --timestamp=none $@

app: dylib launcher
	@rm -rf $(APP)
	@mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources
	@cp resources/Info.plist $(APP)/Contents/Info.plist
	@cp $(LAUNCHER) $(APP)/Contents/MacOS/AntigravityProxyLauncher
	@cp $(DYLIB) $(APP)/Contents/Resources/libantigravity_proxy.dylib
	@cp config.json $(APP)/Contents/Resources/config.json
	@cp resources/config-web/index.html $(APP)/Contents/Resources/config-web.html
	@if [ -f /Applications/Antigravity.app/Contents/Resources/icon.icns ]; then \
		cp /Applications/Antigravity.app/Contents/Resources/icon.icns $(APP)/Contents/Resources/AppIcon.icns; \
	fi
	@codesign --force --deep --sign - --timestamp=none $(APP)
	@echo "Built $(APP)"

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
TEST_BIN_DIR := $(BUILD)/tests
TEST_SOURCES := tests/test_config.cpp tests/test_fakeip.cpp

test: $(TEST_BIN_DIR)/test_config $(TEST_BIN_DIR)/test_fakeip
	$(TEST_BIN_DIR)/test_config
	$(TEST_BIN_DIR)/test_fakeip

$(TEST_BIN_DIR):
	@mkdir -p $(TEST_BIN_DIR)

$(TEST_BIN_DIR)/test_config: tests/test_config.cpp include/nlohmann/json.hpp src/macos/core/Config.hpp | $(TEST_BIN_DIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $<

$(TEST_BIN_DIR)/test_fakeip: tests/test_fakeip.cpp src/macos/network/FakeIP.hpp | $(TEST_BIN_DIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $<

# ---------------------------------------------------------------------------
# Packaging
# ---------------------------------------------------------------------------
DIST_ROOT := dist/antigravity-proxy-macos

dist: app
	@rm -rf $(DIST_ROOT)
	@mkdir -p $(DIST_ROOT)
	@ditto $(APP) $(DIST_ROOT)/AntigravityProxy.app
	@cp setup.sh config.json $(DIST_ROOT)/
	@if [ -f README.md ]; then cp README.md $(DIST_ROOT)/; fi
	@if [ -f README_EN.md ]; then cp README_EN.md $(DIST_ROOT)/; fi
	@if [ -d docs ]; then cp -R docs $(DIST_ROOT)/; fi
	@cp -R scripts $(DIST_ROOT)/scripts
	@cp resources/config-web/index.html $(DIST_ROOT)/config-web.html
	@chmod +x $(DIST_ROOT)/setup.sh $(DIST_ROOT)/scripts/agy-proxy $(DIST_ROOT)/scripts/gui-proxy-env.sh $(DIST_ROOT)/scripts/agp-run $(DIST_ROOT)/scripts/agp-status $(DIST_ROOT)/scripts/agp-diagnose $(DIST_ROOT)/scripts/proxy-env.sh
	@rm -f dist/antigravity-proxy-macos-arm64.tar.gz
	@COPYFILE_DISABLE=1 tar -czf dist/antigravity-proxy-macos-arm64.tar.gz -C dist antigravity-proxy-macos
	@echo "Created dist/antigravity-proxy-macos-arm64.tar.gz"

install: app
	./setup.sh install --yes

release: dist

clean:
	@rm -rf $(BUILD) dist
