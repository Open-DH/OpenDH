# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# The apps: Manager, Installer, the CarPlay/Android Auto screen, the dashboard, Hello and the
# Screensavers picker; also the library of the factory HOME wheel icons.
# Included by Makefile; `make apps OPENDH_DEVKIT=/path/to/DevKit` builds all of them.

KIT        := kit
APP_CFLAGS ?= -std=gnu99 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -march=atom -mtune=atom -fno-stack-protector -D_FORTIFY_SOURCE=0
XLIBS      := -lXft -lXrender -lfontconfig -lfreetype -lX11 -lrt -lm
GLLIBS     := -lEGL -lGLESv2
KIT_HDRS   := $(wildcard $(KIT)/*.h)
KIT_C      := $(KIT)/odh_app.c $(KIT)/odh_guard.c $(KIT)/odh_input.c
MGR        := apps/manager
LOOK       := apps/look
APPLET     := installer/applet
DASH       := apps/dashboard
ICONS      := $(DASH)/assets/icons
MARK       := branding/png/opendh-mark-256.png
DRAW       := $(LOOK)/look.c $(MGR)/src/canvas.c $(MGR)/src/text.c $(MGR)/src/model.c
DRAW_HDRS  := $(wildcard $(LOOK)/*.h $(MGR)/src/*.h)
# name=file pairs for the two artwork converters.
pngs        = $(foreach p,$(1),$(lastword $(subst =, ,$(p))))
MGR_ART    := mark=$(MARK) wordmark=branding/png/opendh-wordmark-on-dark-512.png \
              $(foreach n,carplay androidauto space gauge play grid,$(n)=$(ICONS)/$(n).png) \
              $(foreach n,apps updates recovery settings usb check warning back restart trash tick,$(n)=$(MGR)/assets/$(n).png)
APPLET_ART := mark=$(MARK) $(foreach n,usb warning check restart updates recovery trash back,$(n)=$(MGR)/assets/$(n).png)
PROJ_ART   := $(foreach n,carplay androidauto,$(n)=$(ICONS)/$(n).png) $(foreach n,back warning check,$(n)=$(MGR)/assets/$(n).png)
DASH_ART   := manager=$(MGR)/assets/settings.png installer=$(MGR)/assets/recovery.png \
              $(foreach n,androidauto carplay gauge grid play space,$(n)=$(ICONS)/$(n).png) \
              mark=$(DASH)/assets/opendh-mark-128.png@60

APPS_OUT := $(addprefix $(BUILD)/,manager installer projection ao_drive hello ss_app wheel/odh_homeicons.so)

.PHONY: apps manager installer-applet projection dashboard hello screensaver-picker home-icons catalog apps-test
apps: $(APPS_OUT)
manager: $(BUILD)/manager
installer-applet: $(BUILD)/installer
projection: $(BUILD)/projection
dashboard: $(BUILD)/ao_drive
hello: $(BUILD)/hello
screensaver-picker: $(BUILD)/ss_app
home-icons: $(BUILD)/wheel/odh_homeicons.so

$(BUILD)/gen/manager/assets.h: $(MGR)/tools/make_assets.py apps.mk $(call pngs,$(MGR_ART))
	@mkdir -p $(@D)
	$(PYTHON) $< $@ $(MGR_ART)
$(BUILD)/gen/installer/assets.h: $(MGR)/tools/make_assets.py apps.mk $(call pngs,$(APPLET_ART))
	@mkdir -p $(@D)
	$(PYTHON) $< $@ $(APPLET_ART)
$(BUILD)/gen/projection/assets.h: $(MGR)/tools/make_assets.py apps.mk $(call pngs,$(PROJ_ART))
	@mkdir -p $(@D)
	$(PYTHON) $< $@ $(PROJ_ART)
$(BUILD)/gen/dashboard/ad_assets.c: $(DASH)/tools/png2c.py apps.mk $(filter-out %@60,$(call pngs,$(DASH_ART)))
	@mkdir -p $(@D)
	$(PYTHON) $< $@ $(DASH_ART)

MGR_SRC := $(addprefix $(MGR)/src/,main.c ui.c setup_view.c backend.c canvas.c text.c model.c prefs.c setup_state.c startup.c) \
           $(APPLET)/src/installer_core.c $(APPLET)/src/gdh_proc.c
$(BUILD)/manager: $(MGR_SRC) $(DRAW_HDRS) $(KIT_C) $(KIT_HDRS) $(BUILD)/gen/manager/assets.h | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(APP_CFLAGS) -I$(MGR)/src -I$(APPLET)/src -I$(BUILD)/gen/manager -I$(KIT) -o $@ $(MGR_SRC) $(KIT_C) $(XLIBS)

INST_SRC := $(addprefix $(APPLET)/src/,main.c installer_core.c gdh_proc.c) $(DRAW)
$(BUILD)/installer: $(INST_SRC) $(wildcard $(APPLET)/src/*.h) $(DRAW_HDRS) $(KIT_C) $(KIT_HDRS) $(BUILD)/gen/installer/assets.h | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(APP_CFLAGS) -I$(APPLET)/src -I$(LOOK) -I$(MGR)/src -I$(BUILD)/gen/installer -I$(KIT) -o $@ $(INST_SRC) $(KIT_C) $(XLIBS)

PROJ_SRC := apps/projection/src/main.c apps/projection/src/ocbm.c $(DRAW)
$(BUILD)/projection: $(PROJ_SRC) $(wildcard apps/projection/src/*.h) $(DRAW_HDRS) $(KIT_C) $(KIT_HDRS) $(BUILD)/gen/projection/assets.h | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(APP_CFLAGS) -Iapps/projection/src -I$(LOOK) -I$(MGR)/src -I$(BUILD)/gen/projection -I$(KIT) -o $@ $(PROJ_SRC) $(KIT_C) $(XLIBS)

DASH_SRC := $(addprefix $(DASH)/src/,ao_drive.c ad_gfx.c ad_knob.c ad_applets.c ad_ui.c ad_gl.c ad_scene.c) \
            $(addprefix $(KIT)/,odh_exclusive_input.c odh_xtest_forward.c odh_route.c)
$(BUILD)/ao_drive: $(DASH_SRC) $(wildcard $(DASH)/src/*.h) $(KIT)/odh_gl.c $(KIT_HDRS) $(BUILD)/gen/dashboard/ad_assets.c | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(filter-out -Werror -std=gnu99,$(APP_CFLAGS)) -std=c99 -O3 -fomit-frame-pointer -I$(DASH)/src -I$(BUILD)/gen/dashboard -I$(KIT) \
	  -o $@ $(DASH_SRC) $(BUILD)/gen/dashboard/ad_assets.c $(XLIBS) $(GLLIBS) -ldl

HELLO_SRC := apps/hello/src/main.c $(KIT_C) $(KIT)/odh_gl.c
$(BUILD)/hello: $(HELLO_SRC) $(KIT_HDRS) | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(APP_CFLAGS) -I$(KIT) -o $@ $(HELLO_SRC) $(XLIBS) $(GLLIBS)

# The picker shows the curated three scenes; Topo is built but has no card.
THUMBS := $(addprefix screensavers/assets/thumbs/,aurora.png river.png space.png)
$(BUILD)/gen/screensavers/ss_thumbs.h: screensavers/tools/ss_thumbs.py apps.mk $(THUMBS)
	@mkdir -p $(@D)
	$(PYTHON) $< $@ 288 162 18 $(THUMBS)

SSAPP_SRC := screensavers/src/ss_app.c $(DASH)/src/ad_gl.c $(KIT)/odh_guard.c $(KIT)/odh_input.c
$(BUILD)/ss_app: $(SSAPP_SRC) $(wildcard $(DASH)/src/*.h) $(KIT)/odh_gl.c $(KIT_HDRS) $(BUILD)/gen/screensavers/ss_thumbs.h | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(filter-out -Werror,$(APP_CFLAGS)) -DODH_NO_TOPO -I$(DASH)/src -I$(KIT) -I$(BUILD)/gen/screensavers \
	  -o $@ $(SSAPP_SRC) $(XLIBS) $(GLLIBS)

$(BUILD)/wheel/odh_homeicons.so: homescreen/native/odh_homeicons.c apps.mk | $(BUILD)/toolchain.ok
	@mkdir -p $(@D)
	$(OPENDH_CC) -std=gnu99 -Wall -Wextra -Werror -O2 -fPIC -shared -o $@ $< -lpthread -ldl

# Sign what was built into one catalog. See catalog/build.py --help for the four inputs.
catalog:
	@test -n '$(KEY)' -a -n '$(PROFILE)' -a -n '$(UNIT_ROOT)' -a -n '$(OUT)' || \
	  { echo "make catalog needs KEY=, PROFILE=, UNIT_ROOT= and OUT="; exit 2; }
	$(PYTHON) catalog/build.py --build '$(BUILD)' --key '$(KEY)' --profile '$(PROFILE)' --unit-root '$(UNIT_ROOT)' --out '$(OUT)'

# Host tests of the apps' pure C logic.
HOSTCC      ?= cc
HOST_CFLAGS := -std=gnu99 -Wall -Wextra -Werror -O2 -I$(MGR)/src
APPS_TEST   := $(BUILD)/apps-test
apps-test:
	@mkdir -p $(APPS_TEST)
	$(HOSTCC) $(HOST_CFLAGS) $(MGR)/tests/test_model.c $(MGR)/src/model.c -o $(APPS_TEST)/model && $(APPS_TEST)/model
	$(HOSTCC) $(HOST_CFLAGS) $(MGR)/tests/test_prefs.c $(MGR)/src/prefs.c $(MGR)/src/model.c -o $(APPS_TEST)/prefs && $(APPS_TEST)/prefs
	$(HOSTCC) $(HOST_CFLAGS) $(MGR)/tests/test_setup.c $(MGR)/src/setup_state.c -o $(APPS_TEST)/setup && $(APPS_TEST)/setup
	$(HOSTCC) $(HOST_CFLAGS) $(MGR)/tests/test_startup.c $(MGR)/src/startup.c -o $(APPS_TEST)/startup && $(APPS_TEST)/startup
