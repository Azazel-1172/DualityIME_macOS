# 兩儀輸入法 for macOS. The Xcode command line tools are enough (xcode-select --install): no Xcode, no CMake.
#
#   make               the input method (macos/build/DualityIME.app) and the engine tools
#   make install       into ~/Library/Input Methods; the first time, add it yourself: System Settings > Keyboard >
#                      Input Sources > Edit > + (macOS lets only the user; not listed: log out and in). And
#                      「兩儀輸入法 設定」into /Applications (~/Applications if that is not writable), which opens the
#                      settings window: the Windows version's Start menu shortcut
#   make uninstall     take both out again (the typing memory in ~/Library/Application Support/DualityIME stays)
#   make check         everything below: the engine tests, the two engines compared, the end-to-end cases
#     make test        upstream's unit tests (tests/: the engines, 日文, the tools) and macOS's (macos/tests: the sync
#                      tool, the helper apps)
#     make compare     tools/compare.py: the Python and C++ engines key by key (COMPARE="30 1 --jobs 4")
#     make e2e         upstream's end-to-end key scripts (cpp/tools/*.txt) through the macOS front end (E2E="-v file")
#   make live          the same key scripts typed into a real text view through the installed input method (make install
#                      first; the screen unlocked; it takes the keyboard focus a few minutes - LIVE="-v file", "--plain")
#   make preview       the input method's windows drawn into macos/build/preview/*.png (light and dark)
#   make dist          a package for other Macs: a universal build (Apple 晶片 and Intel, in macos/build/universal) zipped
#                      with macos/dist's install.sh, uninstall.sh and 安裝說明.txt (macos/build/dist/*.zip)
#   make sync          bring upstream in from ../DualityIME (git -C ../DualityIME pull first; SYNC="--dry-run")
#   make clean
#
# ARCHS="arm64 x86_64" builds a universal input method; BUNDLE_ID changes its identifier (it must contain
# ".inputmethod."). The files from upstream (engine/, cpp/engine/, data/, tests/, tools/...) come from `make sync`:
# never edited here (see CLAUDE.md).

BUILD     := macos/build
# this Mac's chip: hw.optional.arm64 is 1 on Apple 晶片 even in a terminal opened with Rosetta (uname -m says x86_64
# there, and the input method would be built for Intel and run under Rosetta)
ARCHS     ?= $(shell [ "$$(sysctl -n hw.optional.arm64 2>/dev/null)" = 1 ] && echo arm64 || echo x86_64)
BUNDLE_ID ?= org.dualityime.inputmethod.DualityIME
# the two helper apps in it (the settings window, 框選查詢): ids without ".inputmethod." (they are no input methods)
SETTINGS_ID ?= org.dualityime.settings
LOOKUP_ID ?= org.dualityime.lookup
# 「兩儀輸入法 設定」in 應用程式, which opens the settings window
LAUNCHER_ID ?= org.dualityime.launcher
VERSION   := $(shell cat VERSION)
# (macOS 13.3: std::to_chars of a double, which json.cpp writes numbers with, came then)
MIN_MACOS := 13.3
INSTALL_DIR ?= $(HOME)/Library/Input Methods
APPS_DIR ?= $(shell [ -w /Applications ] && echo /Applications || echo "$(HOME)/Applications")
APPS_NAME := 兩儀輸入法 設定.app

CXX      := clang++
ARCHFLAGS := $(foreach a,$(ARCHS),-arch $(a)) -mmacosx-version-min=$(MIN_MACOS)
CXXFLAGS := -std=c++17 -O2 -g $(ARCHFLAGS) -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter \
            -Wno-unused-private-field -MMD -MP
# upstream's engine is written for MSVC's warnings: these of clang's are noise there
ENGINE_FLAGS := -include macos/engine/platform.h -Icpp/engine -Imacos/engine -Wno-c++20-extensions \
                -Wno-unused-function -Wno-sign-compare
OBJCFLAGS := -fobjc-arc -fmodules
# a Python with numpy (the language model's tests): an x86_64 numpy under a universal Python runs under Rosetta
PYTHON ?= $(shell python3 -c 'import numpy' 2>/dev/null && echo python3 || \
            (arch -x86_64 python3 -c 'import numpy' 2>/dev/null && echo 'arch -x86_64 python3') || echo python3)

ENGINE_SRC := $(wildcard cpp/engine/*.cpp) macos/engine/files.cpp macos/engine/host.cpp
ENGINE_OBJ := $(patsubst %.cpp,$(BUILD)/obj/%.o,$(ENGINE_SRC))
FRONT_SRC  := macos/ime/frontend.cpp
FRONT_OBJ  := $(patsubst %.cpp,$(BUILD)/obj/%.o,$(FRONT_SRC))
IME_SRC    := $(wildcard macos/ime/*.mm)
IME_OBJ    := $(patsubst %.mm,$(BUILD)/obj/%.o,$(IME_SRC))
# 自訂外觀's animated photos (#56): the windows and sz_trace --anim read them
ANIM_OBJ   := $(BUILD)/obj/macos/common/anim_image.o

APP      := $(BUILD)/DualityIME.app
APP_BIN  := $(APP)/Contents/MacOS/DualityIME
APP_RES  := $(APP)/Contents/Resources

.PHONY: all engine app trace install uninstall dist check test compare e2e places live preview sync clean
all: app trace

engine: $(BUILD)/libsz_engine.a
# sz_trace (tools/compare.py), sz_ja and sz_jasession (日文: tools/ja_compare.py, tests/test_ja_*.py)
trace: $(BUILD)/sz_trace $(BUILD)/sz_ja $(BUILD)/sz_jasession

$(BUILD)/obj/cpp/%.o: cpp/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(ENGINE_FLAGS) -c $< -o $@

$(BUILD)/obj/macos/engine/%.o: macos/engine/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(ENGINE_FLAGS) -c $< -o $@

$(BUILD)/obj/macos/ime/%.o: macos/ime/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(ENGINE_FLAGS) -Imacos/ime -c $< -o $@

$(BUILD)/obj/macos/ime/%.o: macos/ime/%.mm
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(OBJCFLAGS) $(ENGINE_FLAGS) -Imacos/ime -Icpp/tip -Icpp/common -c $< -o $@

$(BUILD)/obj/macos/tests/%.o: macos/tests/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(ENGINE_FLAGS) -Imacos/ime -c $< -o $@

$(BUILD)/obj/macos/tests/%.o: macos/tests/%.mm
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(OBJCFLAGS) $(ENGINE_FLAGS) -Imacos/ime -Icpp/tip -Icpp/common -c $< -o $@

# 自訂外觀's animated photos (upstream's cpp/common/anim_image.h; macOS's reader): sz_trace --anim and the windows
$(BUILD)/obj/macos/common/%.o: macos/common/%.mm
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(OBJCFLAGS) $(ENGINE_FLAGS) -Icpp/common -c $< -o $@

$(BUILD)/libsz_engine.a: $(ENGINE_OBJ)
	@rm -f $@
	libtool -static -o $@ $^ 2>/dev/null || ar rcs $@ $^

$(BUILD)/sz_trace: $(BUILD)/obj/cpp/tools/trace.o $(ANIM_OBJ) $(BUILD)/libsz_engine.a
	$(CXX) $(ARCHFLAGS) $^ -o $@ -framework CoreGraphics -framework ImageIO -framework CoreFoundation

$(BUILD)/sz_ja: $(BUILD)/obj/cpp/tools/ja_tool.o $(BUILD)/libsz_engine.a
	$(CXX) $(ARCHFLAGS) $^ -o $@

$(BUILD)/sz_jasession: $(BUILD)/obj/cpp/tools/ja_session_test.o $(BUILD)/libsz_engine.a
	$(CXX) $(ARCHFLAGS) $^ -o $@

# ---- the input method ----------------------------------------------------------------------------------------

app: $(APP_BIN) $(APP)/Contents/Info.plist $(APP_RES)/DualityIME.tiff $(APP_RES)/data/lexicon.txt \
     $(APP_RES)/zh-Hant.lproj/InfoPlist.strings $(APP_RES)/en.lproj/InfoPlist.strings helpers launcher
	codesign --force --sign - --timestamp=none $(SETTINGS_APP) >/dev/null
	codesign --force --sign - --timestamp=none $(LOOKUP_APP) >/dev/null
	codesign --force --sign - --timestamp=none $(APP) >/dev/null
	codesign --force --sign - --timestamp=none $(LAUNCHER_APP) >/dev/null
	@echo "built $(APP) ($(VERSION), $(ARCHS))"

# the helper apps, in Contents/SharedSupport: the settings window (upstream's page, settings/ui, in a WKWebView) and
# 框選查詢 (the input method opens it on two Control taps)
SHARED := $(APP)/Contents/SharedSupport
SETTINGS_APP := $(SHARED)/DualityIMESettings.app
LOOKUP_APP := $(SHARED)/DualityIMELookup.app
.PHONY: helpers
helpers: $(SETTINGS_APP)/Contents/MacOS/DualityIMESettings $(SETTINGS_APP)/Contents/Info.plist \
         $(SETTINGS_APP)/Contents/Resources/ui/index.html $(SETTINGS_APP)/Contents/Resources/mac.js \
         $(SETTINGS_APP)/Contents/Resources/DualityIME.icns \
         $(LOOKUP_APP)/Contents/MacOS/DualityIMELookup $(LOOKUP_APP)/Contents/Info.plist

# 「兩儀輸入法 設定」for 應用程式 (make install copies it there under that name): opens the settings window above
LAUNCHER_APP := $(BUILD)/DualityIMELauncher.app
.PHONY: launcher
launcher: $(LAUNCHER_APP)/Contents/MacOS/DualityIMELauncher $(LAUNCHER_APP)/Contents/Info.plist \
          $(LAUNCHER_APP)/Contents/Resources/DualityIME.icns

$(LAUNCHER_APP)/Contents/MacOS/DualityIMELauncher: $(BUILD)/obj/macos/apps/launcher.o
	@mkdir -p $(dir $@)
	$(CXX) $(ARCHFLAGS) $^ -o $@ -framework Cocoa

$(LAUNCHER_APP)/Contents/Info.plist: macos/apps/launcher.plist VERSION Makefile
	$(HELPER_PLIST)

# the app icon (the settings window's, the launcher's): icons/中英混打.svg in colour, as Windows' installer/app.ico
$(BUILD)/DualityIME.icns: $(BUILD)/make_icon icons/中英混打.svg
	rm -rf $(BUILD)/DualityIME.iconset
	$(BUILD)/make_icon --app icons/中英混打.svg $(BUILD)/DualityIME.iconset
	iconutil -c icns -o $@ $(BUILD)/DualityIME.iconset

%/Contents/Resources/DualityIME.icns: $(BUILD)/DualityIME.icns
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/obj/macos/apps/%.o: macos/apps/%.mm
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(OBJCFLAGS) -Imacos/apps -Icpp/common -c $< -o $@

# (自訂外觀: a GIF or APNG shrunk is read by the input method's own reader, anim_image - its files through the engine's)
$(SETTINGS_APP)/Contents/MacOS/DualityIMESettings: $(BUILD)/obj/macos/apps/settings.o $(ANIM_OBJ) $(BUILD)/libsz_engine.a
	@mkdir -p $(dir $@)
	$(CXX) $(ARCHFLAGS) $^ -o $@ -framework Cocoa -framework WebKit -framework ImageIO -framework UniformTypeIdentifiers

$(LOOKUP_APP)/Contents/MacOS/DualityIMELookup: $(BUILD)/obj/macos/apps/lookup.o
	@mkdir -p $(dir $@)
	$(CXX) $(ARCHFLAGS) $^ -o $@ -framework Cocoa -framework AVFoundation

HELPER_PLIST = @mkdir -p $(dir $@) && sed -e 's/@SETTINGS_ID@/$(SETTINGS_ID)/g' -e 's/@LOOKUP_ID@/$(LOOKUP_ID)/g' \
               -e 's/@LAUNCHER_ID@/$(LAUNCHER_ID)/g' -e 's/@VERSION@/$(VERSION)/g' -e 's/@MIN_MACOS@/$(MIN_MACOS)/g' \
               $< > $@
$(SETTINGS_APP)/Contents/Info.plist: macos/apps/settings.plist VERSION Makefile
	$(HELPER_PLIST)
$(LOOKUP_APP)/Contents/Info.plist: macos/apps/lookup.plist VERSION Makefile
	$(HELPER_PLIST)

$(SETTINGS_APP)/Contents/Resources/ui/index.html: $(wildcard settings/ui/*)
	@mkdir -p $(dir $@)
	rsync -a --delete settings/ui/ $(SETTINGS_APP)/Contents/Resources/ui/

$(SETTINGS_APP)/Contents/Resources/mac.js: macos/apps/mac.js
	@mkdir -p $(dir $@)
	cp $< $@

$(APP_BIN): $(IME_OBJ) $(FRONT_OBJ) $(ANIM_OBJ) $(BUILD)/libsz_engine.a
	@mkdir -p $(dir $@)
	$(CXX) $(ARCHFLAGS) $^ -o $@ -framework Cocoa -framework InputMethodKit -framework Carbon -framework ImageIO

$(APP)/Contents/Info.plist: macos/ime/Info.plist VERSION Makefile
	@mkdir -p $(dir $@)
	sed -e 's/@BUNDLE_ID@/$(BUNDLE_ID)/g' -e 's/@VERSION@/$(VERSION)/g' -e 's/@MIN_MACOS@/$(MIN_MACOS)/g' $< > $@

$(APP_RES)/%.lproj/InfoPlist.strings: macos/ime/%.lproj/InfoPlist.strings Makefile
	@mkdir -p $(dir $@)
	sed -e 's/@BUNDLE_ID@/$(BUNDLE_ID)/g' $< > $@

# the menu bar icon, drawn from upstream's vector source
$(APP_RES)/DualityIME.tiff: $(BUILD)/make_icon icons/中英混打.svg
	@mkdir -p $(dir $@)
	$(BUILD)/make_icon icons/中英混打.svg $@

$(BUILD)/make_icon: macos/tools/make_icon.mm
	@mkdir -p $(dir $@)
	$(CXX) -std=c++17 -O2 $(OBJCFLAGS) $< -o $@ -framework Cocoa

# the dictionary and models inside the app (rsync: only what changed is copied again)
$(APP_RES)/data/lexicon.txt: $(shell find data -type f)
	@mkdir -p $(APP_RES)/data
	rsync -a --delete data/ $(APP_RES)/data/

# (macOS must know only the installed copy by the bundle id: the one in macos/build, registered once it was run,
# kept it from the input sources' list - so it is taken out of LaunchServices here)
LSREGISTER := /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
install: app
	@mkdir -p "$(INSTALL_DIR)"
	-@pkill -x DualityIME 2>/dev/null; true
	-@$(LSREGISTER) -u "$(abspath $(APP))" 2>/dev/null; true
	-@$(LSREGISTER) -u "$(abspath $(LAUNCHER_APP))" 2>/dev/null; true
	rsync -a --delete $(APP)/ "$(INSTALL_DIR)/DualityIME.app/"
	@mkdir -p "$(APPS_DIR)"
	rsync -a --delete $(LAUNCHER_APP)/ "$(APPS_DIR)/$(APPS_NAME)/"
	-@$(LSREGISTER) -f "$(APPS_DIR)/$(APPS_NAME)" 2>/dev/null; true
	"$(INSTALL_DIR)/DualityIME.app/Contents/MacOS/DualityIME" --register

uninstall:
	-@"$(INSTALL_DIR)/DualityIME.app/Contents/MacOS/DualityIME" --unregister 2>/dev/null; true
	-@pkill -x DualityIME 2>/dev/null; true
	rm -rf "$(INSTALL_DIR)/DualityIME.app"
	-rm -rf "/Applications/$(APPS_NAME)" "$(HOME)/Applications/$(APPS_NAME)"
	@echo "removed. Your typing memory and settings stay in ~/Library/Application Support/DualityIME"

# ---- a package for other Macs ---------------------------------------------------------------------------------

# its own build folder (a universal build: make does not rebuild the arm64-only objects when ARCHS changes); not
# notarized (an ad-hoc signature), so install.sh takes off the downloaded files' quarantine
DIST_NAME := DualityIME-$(VERSION)-macOS
DIST_DIR  := $(BUILD)/dist/$(DIST_NAME)
dist:
	$(MAKE) app BUILD=$(BUILD)/universal ARCHS="arm64 x86_64"
	rm -rf "$(DIST_DIR)" "$(DIST_DIR).zip"
	@mkdir -p "$(DIST_DIR)"
	ditto $(BUILD)/universal/DualityIME.app "$(DIST_DIR)/DualityIME.app"
	ditto $(BUILD)/universal/DualityIMELauncher.app "$(DIST_DIR)/$(APPS_NAME)"
	cp macos/dist/install.sh macos/dist/uninstall.sh macos/dist/安裝說明.txt VERSION "$(DIST_DIR)/"
	chmod +x "$(DIST_DIR)/install.sh" "$(DIST_DIR)/uninstall.sh"
	cd $(BUILD)/dist && ditto -c -k --norsrc --noextattr --keepParent $(DIST_NAME) $(DIST_NAME).zip
	@echo "built $(DIST_DIR).zip"

# ---- checks ---------------------------------------------------------------------------------------------------

check: test compare e2e places

# every upstream test brought in (make sync leaves out the ones of Windows' files): the engines, the data and model tools,
# 日文, the animated photos (sz_trace --anim, sz_ja, sz_jasession: built first)
UPSTREAM_TESTS := $(patsubst tests/%.py,tests.%,$(sort $(wildcard tests/test_*.py)))
test: helpers trace
	$(PYTHON) -m unittest $(UPSTREAM_TESTS)
	python3 -m unittest discover -s macos/tests -p 'test_*.py'

COMPARE ?= 30 1
compare: $(BUILD)/sz_trace
	$(PYTHON) tools/compare.py $(COMPARE) --exe $(BUILD)/sz_trace

$(BUILD)/dime_e2e: $(BUILD)/obj/macos/tests/e2e.o $(FRONT_OBJ) $(BUILD)/libsz_engine.a
	$(CXX) $(ARCHFLAGS) $^ -o $@

e2e: $(BUILD)/dime_e2e
	$(BUILD)/dime_e2e $(E2E)

# the input method as installed (its own process, InputMethodKit, a real app's text view): not in make check, as it
# needs make install, the screen unlocked, and the keyboard focus for a few minutes
LIVE_APP := $(BUILD)/dime_live.app
$(LIVE_APP)/Contents/MacOS/dime_live: $(BUILD)/obj/macos/tests/live.o $(LIVE_APP)/Contents/Info.plist
	@mkdir -p $(dir $@)
	$(CXX) $(ARCHFLAGS) $< -o $@ -framework Cocoa -framework Carbon
	codesign --force --sign - --timestamp=none $(LIVE_APP) 2>/dev/null

$(LIVE_APP)/Contents/Info.plist: macos/tests/live.plist
	@mkdir -p $(dir $@)
	cp $< $@

live: $(LIVE_APP)/Contents/MacOS/dime_live
	$(LIVE_APP)/Contents/MacOS/dime_live --app "$(INSTALL_DIR)/DualityIME.app" $(LIVE)

# the windows drawn with sample contents (light and dark): a look at them without installing the input method
$(BUILD)/preview-tool: $(BUILD)/obj/macos/tests/preview.o $(BUILD)/obj/macos/ime/panels.o $(FRONT_OBJ) $(ANIM_OBJ) \
                       $(BUILD)/libsz_engine.a
	$(CXX) $(ARCHFLAGS) $^ -o $@ -framework Cocoa -framework ImageIO

# where the windows go next to the text, for the ways apps tell it (macos/tests/places.mm)
$(BUILD)/dime_places: $(BUILD)/obj/macos/tests/places.o $(BUILD)/obj/macos/ime/panels.o $(ANIM_OBJ) $(BUILD)/libsz_engine.a
	$(CXX) $(ARCHFLAGS) $^ -o $@ -framework Cocoa -framework ImageIO

places: $(BUILD)/dime_places
	$(BUILD)/dime_places

preview: $(BUILD)/preview-tool
	rm -rf $(BUILD)/preview && $(BUILD)/preview-tool $(BUILD)/preview

# ---- upstream ---------------------------------------------------------------------------------------------------

SYNC ?=
sync:
	python3 macos/sync/sync_upstream.py $(SYNC)

clean:
	rm -rf $(BUILD)

-include $(shell find $(BUILD)/obj -name '*.d' 2>/dev/null)
