# Native Linux builds. Reuse the Windows source lists and flags; none of
# its recipes are invoked. Outputs never overwrite Windows build/ or dist/.
include Makefile

.DEFAULT_GOAL := linux-all
SHELL := /bin/bash
.DELETE_ON_ERROR:

LNX_BUILD ?= temp/scratch/linux-build
LNX_TOOLCHAIN ?= temp/scratch/linux-toolchain/root/usr
LNX_OBJ := $(LNX_BUILD)/$(ARCH)
LNX_DIST := $(LNX_BUILD)/dist
LNX_COMPAT := $(LNX_BUILD)/compat
ifeq ($(ARCH),x86)
LNX_TRIPLE := i686-w64-mingw32
LNX_OUT := $(LNX_DIST)
else ifeq ($(ARCH),x64)
LNX_TRIPLE := x86_64-w64-mingw32
LNX_OUT := $(LNX_DIST)/x64
else
$(error ARCH must be x86 or x64)
endif
LNX_CXX := "$(LNX_TOOLCHAIN)/bin/$(LNX_TRIPLE)-g++-posix"
LNX_CC := "$(LNX_TOOLCHAIN)/bin/$(LNX_TRIPLE)-gcc-posix"
LNX_AR := "$(LNX_TOOLCHAIN)/bin/$(LNX_TRIPLE)-ar"
LNX_RC := "$(LNX_TOOLCHAIN)/bin/$(LNX_TRIPLE)-windres" --preprocessor="$(LNX_TOOLCHAIN)/bin/$(LNX_TRIPLE)-gcc-posix" --preprocessor-arg=-E --preprocessor-arg=-xc --preprocessor-arg=-DRC_INVOKED
LNX_CPPFLAGS := -I$(LNX_COMPAT)
LNX_CONFIG := $(LNX_OBJ)/config.json
export LNX_CONFIG_VALUES = $(LNX_TRIPLE)|$(CXXFLAGS)|$(GUI_FLAGS)|$(DUI_FLAGS)|$(LZMA_FLAGS)|$(INCLUDES)|$(GUI_INCLUDES)|$(LDLIBS)|$(GUI_LDLIBS)|$(LDFLAGS)|$(APP_SRC)|$(GUI_SRC)|$(DUI_CPP)

LNX_APP_OBJS := $(patsubst src/%.cpp,$(LNX_OBJ)/app/%.o,$(APP_SRC))
LNX_GUI_OBJS := $(patsubst src/gui/%.cpp,$(LNX_OBJ)/gui/%.o,$(GUI_SRC))
LNX_LZMA_OBJS := $(addprefix $(LNX_OBJ)/lzma/,$(addsuffix .o,$(LZMA_NAMES)))
LNX_DUI_OBJS := $(addprefix $(LNX_OBJ)/duilib/,$(notdir $(DUI_CPP:.cpp=.o))) $(LNX_OBJ)/duilib/stb_image.o
LNX_APP := $(LNX_OBJ)/libapp.a
LNX_DUI := $(LNX_OBJ)/libduilib.a
LNX_CLI := $(LNX_OUT)/$(CLI_NAME)
LNX_GUI := $(LNX_OUT)/$(GUI_NAME)
LNX_CHECK := $(LNX_OUT)/$(CHECK_NAME)

.PHONY: linux-all linux-helpers
.PHONY: linux-config-force
.SECONDARY:
$(LNX_CONFIG): linux-config-force
	@$(PYTHON) tools/linux-build-files.py config --build "$(LNX_BUILD)" --arch "$(ARCH)" --toolchain "$(LNX_TOOLCHAIN)"

$(LNX_APP_OBJS) $(LNX_GUI_OBJS) $(LNX_LZMA_OBJS) $(LNX_DUI_OBJS): $(LNX_CONFIG)
$(LNX_OBJ)/cli_rc.o $(LNX_OBJ)/gui_rc.o $(LNX_OBJ)/launcher_cli_rc.o $(LNX_OBJ)/launcher_ui_rc.o: $(LNX_CONFIG)
$(LNX_CLI) $(LNX_GUI) $(LNX_CHECK): $(LNX_CONFIG)
linux-all: $(LNX_CLI) $(LNX_GUI) $(LNX_CHECK)
ifeq ($(ARCH),x86)
linux-all: linux-helpers
endif

$(LNX_OBJ)/app/%.o: src/%.cpp
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(LNX_CPPFLAGS) $(INCLUDES) -MMD -MP -c "$<" -o "$@"

$(LNX_OBJ)/gui/%.o: src/gui/%.cpp
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(GUI_FLAGS) $(LNX_CPPFLAGS) $(GUI_INCLUDES) -MMD -MP -c "$<" -o "$@"

$(LNX_OBJ)/lzma/%.o: third_party/lzma-sdk/C/%.c
	@mkdir -p "$(@D)"
	$(LNX_CC) $(LZMA_FLAGS) -MMD -MP -c "$<" -o "$@"

$(LNX_OBJ)/duilib/%.o: %.cpp
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(DUI_FLAGS) $(LNX_CPPFLAGS) -MMD -MP -c "$<" -o "$@"

$(LNX_OBJ)/duilib/stb_image.o: $(DUI_ROOT)/Utils/stb_image.c
	@mkdir -p "$(@D)"
	$(LNX_CC) -O1 -w -DUNICODE -D_UNICODE -DWIN32 -D_WIN32_WINNT=0x0601 -D_stdcall=__stdcall -DUILIB_STATIC -isystem $(DUI_ROOT) -MMD -MP -c "$<" -o "$@"

$(LNX_APP): $(LNX_APP_OBJS) $(LNX_LZMA_OBJS) Makefile tools/linux.mk tools/duilib.mk
	@mkdir -p "$(@D)"
	@rm -f "$@"
	$(LNX_AR) rcs "$@" $(LNX_APP_OBJS) $(LNX_LZMA_OBJS)

$(LNX_DUI): $(LNX_DUI_OBJS) Makefile tools/linux.mk tools/duilib.mk
	@mkdir -p "$(@D)"
	@rm -f "$@"
	$(LNX_AR) rcs "$@" $(LNX_DUI_OBJS)

define lnx-version
$(LNX_OBJ)/versioninfo/$(1).rc: src/common/version.h tools/gen-versioninfo.py
	$$(PYTHON) tools/gen-versioninfo.py --out "$$@" --profile $(2) --original $(3)
endef
$(eval $(call lnx-version,cli,cli,$(CLI_NAME)))
$(eval $(call lnx-version,gui,gui,$(GUI_NAME)))
$(eval $(call lnx-version,check,check,$(CHECK_NAME)))
$(eval $(call lnx-version,launcher-cli,launcher-cli,SeedRecover.exe))
$(eval $(call lnx-version,launcher-ui,launcher-ui,SeedRecoverUI.exe))
$(eval $(call lnx-version,launcher-check,launcher-check,SeedRecoverCheck.exe))
$(eval $(call lnx-version,ea,ea,zj-ea-apply.exe))
$(eval $(call lnx-version,boot,boot,zj-restore-boot.exe))

$(LNX_OBJ)/versioninfo/%.o: $(LNX_OBJ)/versioninfo/%.rc $(LNX_CONFIG)
	$(LNX_RC) -I . "$<" -o "$@"

$(LNX_OBJ)/cli_rc.o: $(CLI_RC) src/cli/SeedRecover.manifest resources/SeedRecover.ico
	@mkdir -p "$(@D)"
	$(LNX_RC) -I src/cli -I resources "$(CLI_RC)" -o "$@"

$(LNX_OBJ)/gui_rc.o: $(GUI_RC) src/gui/SeedRecoverUI.manifest resources/SeedRecover.ico
	@mkdir -p "$(@D)"
	$(LNX_RC) -I src/gui -I resources $(if $(filter x86,$(ARCH)),-DZJ_GUI_NO_ICON) "$(GUI_RC)" -o "$@"

$(LNX_CLI): $(CLI_MAIN) $(LNX_OBJ)/cli_rc.o $(LNX_OBJ)/versioninfo/cli.o $(LNX_APP) $(WIMLIB)/libwim-15.dll src/common/version.h
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(LNX_CPPFLAGS) $(INCLUDES) $(CLI_MAIN) $(LNX_OBJ)/cli_rc.o $(LNX_OBJ)/versioninfo/cli.o $(LNX_APP) -o "$@" $(LDFLAGS) $(LDLIBS)

$(LNX_CHECK): $(CHECK_MAIN) $(LNX_OBJ)/versioninfo/check.o $(LNX_APP) $(WIMLIB)/libwim-15.dll src/common/version.h
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(LNX_CPPFLAGS) $(INCLUDES) $(CHECK_MAIN) $(LNX_OBJ)/versioninfo/check.o $(LNX_APP) -o "$@" $(LDFLAGS) $(LDLIBS) -lcomdlg32

$(LNX_GUI): $(LNX_GUI_OBJS) $(LNX_OBJ)/gui_rc.o $(LNX_OBJ)/versioninfo/gui.o $(LNX_APP) $(LNX_DUI) $(WIMLIB)/libwim-15.dll src/common/version.h
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(GUI_FLAGS) $(LNX_CPPFLAGS) $(GUI_INCLUDES) $(LNX_GUI_OBJS) $(LNX_OBJ)/gui_rc.o $(LNX_OBJ)/versioninfo/gui.o $(LNX_APP) $(LNX_DUI) -o "$@" -static -mwindows -s $(GUI_LDLIBS) -L$(WIMLIB) -l:libwim-15.dll

# These targets are reached only by the x86 invocation, like the original
# Windows launchers/helpers. Never rewrite the checked-in bootfiles binaries.
LNX_HELPERS := $(LNX_DIST)/SeedRecover.exe $(LNX_DIST)/SeedRecoverUI.exe $(LNX_DIST)/SeedRecoverCheck.exe $(LNX_DIST)/SeedRecoverUpdater.exe $(LNX_DIST)/bootfiles/zj-ea-apply.exe $(LNX_DIST)/bootfiles/zj-restore-boot.exe
linux-helpers: $(LNX_HELPERS)
$(LNX_HELPERS): $(LNX_CONFIG)

$(LNX_OBJ)/launcher_cli_rc.o: src/launcher/SeedRecoverLauncherCLI.rc src/cli/SeedRecover.manifest
	@mkdir -p "$(@D)"
	$(LNX_RC) -I src/cli src/launcher/SeedRecoverLauncherCLI.rc -o "$@"

$(LNX_OBJ)/launcher_ui_rc.o: src/launcher/SeedRecoverLauncherUI.rc src/gui/SeedRecoverUI.manifest resources/SeedRecover.ico
	@mkdir -p "$(@D)"
	$(LNX_RC) -I resources -I src/gui src/launcher/SeedRecoverLauncherUI.rc -o "$@"

$(LNX_DIST)/SeedRecover.exe: src/launcher/launcher.cpp $(LNX_OBJ)/launcher_cli_rc.o $(LNX_OBJ)/versioninfo/launcher-cli.o
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(filter %.cpp %.o,$^) -o "$@" -static -mconsole -s -luser32

$(LNX_DIST)/SeedRecoverUI.exe: src/launcher/launcher.cpp $(LNX_OBJ)/launcher_ui_rc.o $(LNX_OBJ)/versioninfo/launcher-ui.o
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) -DZJ_LAUNCH_GUI $(filter %.cpp %.o,$^) -o "$@" -static -mwindows -s -luser32

$(LNX_DIST)/SeedRecoverCheck.exe: src/launcher/launcher.cpp $(LNX_OBJ)/versioninfo/launcher-check.o
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) -DZJ_LAUNCH_CHECK $(filter %.cpp %.o,$^) -o "$@" -static -mconsole -s -luser32

$(LNX_DIST)/SeedRecoverUpdater.exe: $(UPDATER_SRC) src/common/version.h
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(UPDATER_SRC) -o "$@" -static -mwindows -municode -s -lbcrypt -ladvapi32 -lshell32

$(LNX_DIST)/bootfiles/zj-ea-apply.exe: $(EA_APPLY_SRC) $(LNX_OBJ)/versioninfo/ea.o src/common/version.h
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(INCLUDES) $(EA_APPLY_SRC) $(LNX_OBJ)/versioninfo/ea.o -o "$@" -static -mconsole -municode -s -lntdll -ladvapi32

$(LNX_DIST)/bootfiles/zj-restore-boot.exe: $(BOOT_CLEANUP_SRC) $(LNX_OBJ)/versioninfo/boot.o src/common/version.h src/boot/bcd.h src/boot/bootnames.h src/boot/cleanup_marker.h
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(INCLUDES) $(BOOT_CLEANUP_SRC) $(LNX_OBJ)/versioninfo/boot.o -o "$@" -static -mconsole -municode -s -ladvapi32 -lshell32

-include $(LNX_APP_OBJS:.o=.d) $(LNX_GUI_OBJS:.o=.d) $(LNX_LZMA_OBJS:.o=.d) $(LNX_DUI_OBJS:.o=.d)

# Same Windows portable entry points as Makefile, built by the Linux cross tools.
# GUI x86 and CLI x86 travel inside both packages for the in-app pack command.
$(eval $(call lnx-version,pstub,pstub,portable-stub.exe))
$(eval $(call lnx-version,pstub-gui,pstub-gui,portable-stub-gui.exe))
LNX_PORTABLE := $(LNX_OBJ)/portable
LNX_WORKER_SRC := src/tools/portable_main.cpp src/common/portable_cache.cpp src/common/wait.cpp src/common/lzma_codec.cpp src/common/i18n.cpp src/common/selfarch.cpp
LNX_WORKER_DEPS := $(LNX_WORKER_SRC) $(wildcard src/common/*.h) src/tools/portable_runtime_files.inc $(LNX_LZMA_OBJS)
LNX_WORKER_LIBS := -static -municode -s -lshell32 -luser32 -lbcrypt
LNX_ENTRY := $(if $(filter x86,$(ARCH)),_PortableEntry@0,PortableEntry)
LNX_BOOT_FLAGS := -Os -std=c11 $(WARN_FLAGS) -Wno-error=cast-function-type -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 -ffreestanding -fno-builtin -fno-stack-protector -nostdlib
LNX_BOOT_LIBS := -s -Wl,-e,$(LNX_ENTRY) -lkernel32 -lshell32 -luser32 -lgcc
LNX_GUI_RES := $(LNX_PORTABLE)/icon.o $(LNX_OBJ)/versioninfo/pstub-gui.o
LNX_CLI_RES := $(LNX_OBJ)/versioninfo/pstub.o
LNX_STUB_SRC := src/tools/portable_bootstrap.c src/tools/portable_runtime_files.inc
linux-all: $(LNX_PORTABLE)/portable-stub-gui.exe
ifeq ($(ARCH),x86)
linux-all: $(LNX_PORTABLE)/portable-stub.exe
endif

$(LNX_PORTABLE)/icon.o: src/tools/portable.rc resources/SeedRecover.ico src/gui/SeedRecoverUI.manifest $(LNX_CONFIG)
	@mkdir -p "$(@D)"
	$(LNX_RC) -I . "$<" -o "$@"

$(LNX_PORTABLE)/worker-gui.exe: $(LNX_WORKER_DEPS) $(LNX_GUI_RES)
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(LNX_CPPFLAGS) $(LNX_WORKER_SRC) $(LNX_LZMA_OBJS) $(LNX_GUI_RES) -o "$@" -mwindows $(LNX_WORKER_LIBS)

$(LNX_PORTABLE)/worker-cli.exe: $(LNX_WORKER_DEPS) $(LNX_CLI_RES)
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(CXXFLAGS) $(LNX_CPPFLAGS) $(LNX_WORKER_SRC) $(LNX_LZMA_OBJS) $(LNX_CLI_RES) -o "$@" -mconsole $(LNX_WORKER_LIBS)

$(LNX_PORTABLE)/embedded-%.rc: $(LNX_PORTABLE)/worker-%.exe tools/gen-bootstrap-resources.py src/tools/portable_runtime_files.inc $(wildcard $(UCRT)/*.dll)
	$(PYTHON) tools/gen-bootstrap-resources.py "$<" "$@" --arch $(ARCH) --relative

$(LNX_PORTABLE)/embedded-%.o: $(LNX_PORTABLE)/embedded-%.rc $(LNX_CONFIG)
	$(LNX_RC) -I . "$<" -o "$@"

$(LNX_PORTABLE)/portable-stub-gui.exe: $(LNX_STUB_SRC) $(LNX_PORTABLE)/embedded-gui.o $(LNX_GUI_RES)
	$(LNX_CC) $(LNX_BOOT_FLAGS) "$<" $(filter %.o,$^) -o "$@" -mwindows $(LNX_BOOT_LIBS)

$(LNX_PORTABLE)/portable-stub.exe: $(LNX_STUB_SRC) $(LNX_PORTABLE)/embedded-cli.o $(LNX_CLI_RES)
	$(LNX_CC) $(LNX_BOOT_FLAGS) "$<" $(filter %.o,$^) -o "$@" -mconsole $(LNX_BOOT_LIBS)

# Standalone preview: only the wizard, its dialogs, translations and Duilib.
# Keep its objects separate so the embedded-only resource loader is never
# reused in a production executable (or vice versa).
LNX_PREVIEW := $(LNX_OBJ)/preview
LNX_PREVIEW_GUI := ui_skin wizard_paint wizard_view confirm_dlg passwd_dlg initdisk_dlg
LNX_PREVIEW_OBJS := $(addprefix $(LNX_PREVIEW)/,$(addsuffix .o,$(LNX_PREVIEW_GUI))) $(LNX_PREVIEW)/i18n.o $(LNX_PREVIEW)/wizard_preview.o
LNX_PREVIEW_RES := $(LNX_PREVIEW)/preview_rc.o
LNX_PREVIEW_LIBS := $(WIZARD_DEMO_LIBS)
.PHONY: linux-preview
linux-preview: $(LNX_PREVIEW)/SeedRe-Demo.exe

$(LNX_PREVIEW)/wizard_preview.o: tests/wizard_preview.cpp
$(LNX_PREVIEW)/i18n.o: src/common/i18n.cpp
$(foreach unit,$(LNX_PREVIEW_GUI),$(eval $(LNX_PREVIEW)/$(unit).o: src/gui/$(unit).cpp))
$(LNX_PREVIEW_OBJS): $(LNX_CONFIG)
	@mkdir -p "$(@D)"
	$(LNX_CXX) $(GUI_FLAGS) $(LNX_CPPFLAGS) $(GUI_INCLUDES) -DSEEDRE_PREVIEW -MMD -MP -c "$(filter %.cpp,$^)" -o "$@"

$(LNX_PREVIEW_RES): tests/wizard_preview.rc tests/wizard_preview.manifest src/common/version.h resources/SeedRecover.ico skin/main.xml skin/confirm.xml skin/passwd.xml lang/en.lang $(LNX_CONFIG)
	@mkdir -p "$(@D)"
	$(LNX_RC) -I tests -I skin -I lang -I resources "$<" -o "$@"

$(LNX_PREVIEW)/SeedRe-Demo.exe: $(LNX_PREVIEW_OBJS) $(LNX_PREVIEW_RES) $(LNX_DUI)
	$(LNX_CXX) $(LNX_PREVIEW_OBJS) $(LNX_PREVIEW_RES) $(LNX_DUI) -o "$@" -static -mwindows -municode -s $(LNX_PREVIEW_LIBS)

-include $(LNX_PREVIEW_OBJS:.o=.d)
