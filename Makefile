# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# OpenDH product build. `make help` lists the targets.
#
#   make host-test                          needs a C compiler and Python 3 only
#   make OPENDH_DEVKIT=/path/to/DevKit      head-unit binary, compiled with the DevKit's SDK
#
# The compiler comes from the DevKit (`genesisctl sdk env`). To use another one, set
# OPENDH_CC to a single command that already targets i686 with glibc 2.15 or older.

BUILD   ?= build
PYTHON  ?= python3
APP     := $(BUILD)/genesis_carplay

ifneq ($(OPENDH_DEVKIT),)
GENESISCTL := $(OPENDH_DEVKIT)/genesisctl
ifeq ($(OPENDH_CC),)
OPENDH_CC := $(shell '$(GENESISCTL)' sdk env 2>/dev/null | sed -n "s/^export OPENDH_CC='\(.*\)'$$/\1/p")
endif
endif

CFLAGS  ?= -std=c99 -Os -Wall -Wextra -Wno-unused-result -fno-stack-protector
LDLIBS  ?= -lusb-1.0 -lrt -lm -lX11 -lXi -lasound -lpthread -ldl
INCLUDE := -Icarplay/src -Icarplay/adapter

SRC  := main instance_lock video audio touch audio_route source_policy keys keys_xtest \
        xtest_forward uinput_relay mic mic_mix voice_out mic_clock cluster_nav echo_cancel
ADPT := cpc200_usb cpc200_session
OBJS := $(SRC:%=$(BUILD)/obj/%.o) $(ADPT:%=$(BUILD)/obj/%.o)
HDRS := $(wildcard carplay/src/*.h carplay/adapter/*.h)

SAVERS      := $(addprefix $(BUILD)/,ss_space ss_river ss_aurora ss_topo)
SS          := screensavers
SS_SHARED   := kit
SS_KIT      := $(SS_SHARED)/odh_guard.c $(SS_SHARED)/odh_input.c
SS_KIT_HDRS := $(wildcard $(SS_SHARED)/*.h) $(SS)/src/ss_keys.h
SS_CFLAGS   ?= -std=c99 -D_XOPEN_SOURCE=700 -O2 -march=atom -Wall -Wextra -fno-stack-protector
SS_LDLIBS   ?= -lX11 -lEGL -lGLESv2 -lrt -lm
SS_PROFILES := river aurora topo space

.PHONY: all carplay screensavers cluster-shim help doctor host-test installer-test installer-applet installer-applet-test emulator-test emulator-test-screensavers docs-check check-abi clean
all: carplay screensavers apps
carplay: $(APP)
screensavers: $(SAVERS)

help:
	@echo "make host-test                      unit tests on this computer"
	@echo "make installer-test                 only the installer's unit tests"
	@echo "make installer-applet-test          installer applet core tests (host compiler)"
	@echo "make doctor     [OPENDH_DEVKIT=DIR] what is missing for each step"
	@echo "make            OPENDH_DEVKIT=DIR   build everything for the head unit into $(BUILD)/"
	@echo "make carplay | screensavers | apps  build one group"
	@echo "make catalog KEY= PROFILE= UNIT_ROOT= OUT=  sign what was built into one catalog"
	@echo "make manager | projection | dashboard | hello   build one app"
	@echo "make installer-applet OPENDH_DEVKIT=DIR  build the installer applet into $(BUILD)/installer"
	@echo "make cluster-shim                   the AppNavi library of cluster/, not part of the default build"
	@echo "make check-abi  OPENDH_DEVKIT=DIR   build, then check it against the head unit's ABI"
	@echo "make emulator-test OPENDH_DEVKIT=DIR  build, then the CarPlay suite in the DevKit's emulator"
	@echo "make emulator-test-screensavers OPENDH_DEVKIT=DIR  build, then the screensaver suite"
	@echo "make clean                          remove $(BUILD)/"

doctor:
	@OPENDH_CC='$(OPENDH_CC)' OPENDH_DEVKIT='$(OPENDH_DEVKIT)' $(PYTHON) tools/doctor.py

host-test: installer-test installer-applet-test apps-test
	$(PYTHON) carplay/tests/run.py

installer-test:
	$(PYTHON) installer/tests/run_all.py

installer-applet-test:
	$(MAKE) -C installer/applet test OUT='$(BUILD)/installer-applet-test'

# Stops before the first compile when there is no usable target compiler.
$(BUILD)/toolchain.ok:
	@OPENDH_CC='$(OPENDH_CC)' OPENDH_DEVKIT='$(OPENDH_DEVKIT)' $(PYTHON) tools/doctor.py --target
	@mkdir -p $(BUILD)/obj && touch $@

$(BUILD)/obj/%.o: carplay/src/%.c $(HDRS) Makefile | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(CFLAGS) $(INCLUDE) -c -o $@ $<

$(BUILD)/obj/%.o: carplay/adapter/%.c $(HDRS) Makefile | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(CFLAGS) $(INCLUDE) -c -o $@ $<

$(APP): $(OBJS)
	$(OPENDH_CC) $(CFLAGS) -o $@ $(OBJS) $(LDLIBS)

# The shaders and the landscape under Topo become C headers on this computer.
$(BUILD)/ss/glsl.h: $(wildcard $(SS)/src/glsl/*) $(SS)/tools/glsl.py
	@mkdir -p $(@D)
	$(PYTHON) $(SS)/tools/glsl.py $(SS)/src/glsl $@

$(BUILD)/ss/terrain.h: $(SS)/tools/make_terrain.c
	@mkdir -p $(@D)
	$(CC) -O2 -o $(@D)/make_terrain $< -lm
	$(@D)/make_terrain $@ $(@D)/terrain.ppm

$(BUILD)/ss_topo: $(BUILD)/ss/terrain.h

$(BUILD)/ss_space: $(SS)/src/ss_space.c $(SS_KIT) $(SS_KIT_HDRS) Makefile | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(SS_CFLAGS) -I$(SS_SHARED) -o $@ $< $(SS_KIT) $(SS_LDLIBS)

$(BUILD)/ss_%: $(SS)/src/ss_%.c $(SS)/src/sshost.c $(SS)/src/sshost.h $(SS_KIT) $(SS_KIT_HDRS) $(BUILD)/ss/glsl.h Makefile | $(BUILD)/toolchain.ok
	$(OPENDH_CC) $(SS_CFLAGS) -I$(SS_SHARED) -I$(BUILD)/ss -o $@ $< $(SS)/src/sshost.c $(SS_KIT) $(SS_LDLIBS)

# The AppNavi library, for the preload hook and as the stand-in for AppNavi's map engine library
# (cluster/README.md). Built only on request; nothing here installs it.
SHIM_FLAGS := -std=gnu99 -O2 -Wall -Wextra -fPIC -shared
ENGINE     := libredEngine3D.so
cluster-shim: $(BUILD)/cluster/libcnshim.so $(BUILD)/cluster/libamos_gate.so $(BUILD)/cluster/$(ENGINE)

$(BUILD)/cluster/libcnshim.so: cluster/shim/cnshim.c | $(BUILD)/toolchain.ok
	@mkdir -p $(@D)
	$(OPENDH_CC) $(SHIM_FLAGS) -o $@ $< -ldl

$(BUILD)/cluster/libamos_gate.so: cluster/shim/gate.c | $(BUILD)/toolchain.ok
	@mkdir -p $(@D)
	$(OPENDH_CC) $(SHIM_FLAGS) -o $@ $< -ldl

# Linked against an empty library that only carries the path of the real engine.
$(BUILD)/cluster/$(ENGINE): cluster/shim/cnshim.c | $(BUILD)/toolchain.ok
	@mkdir -p $(@D)
	echo 'int cluster_unused;' > $(@D)/engine_path.c
	$(OPENDH_CC) -fPIC -shared -Wl,-soname,/home/meego/cnshim/navlib/$(ENGINE) -o $(@D)/engine_path.so $(@D)/engine_path.c
	$(OPENDH_CC) $(SHIM_FLAGS) -Wl,--no-as-needed -Wl,-soname,$(ENGINE) -o $@ $< $(@D)/engine_path.so -ldl

docs-check:
	$(PYTHON) tools/check_docs.py

check-abi: $(APP) $(SAVERS) apps
	@test -n '$(GENESISCTL)' || { echo "check-abi needs OPENDH_DEVKIT=DIR"; exit 2; }
	'$(GENESISCTL)' sdk check $(APP) $(SAVERS) $(APPS_OUT)

# Needs the DevKit's emulator, prepared once with your own firmware files.
emulator-test: $(APP)
	@test -n '$(GENESISCTL)' || { echo "emulator-test needs OPENDH_DEVKIT=DIR"; exit 2; }
	'$(GENESISCTL)' emulator test --suite-file '$(CURDIR)/carplay/tests/emulator/suite.py' --build '$(abspath $(BUILD))'

# The generic app checks on each screensaver, then the checks beside the frontend. They draw with
# the DevKit's software OpenGL ES.
emulator-test-screensavers: $(APP) $(SAVERS)
	@test -n '$(GENESISCTL)' || { echo "emulator-test-screensavers needs OPENDH_DEVKIT=DIR"; exit 2; }
	OPENDH_CC='$(OPENDH_CC)' $(MAKE) -s -C '$(OPENDH_DEVKIT)/qemu/gles'
	OPENDH_GLES='$(abspath $(OPENDH_DEVKIT))/qemu/gles/out' '$(GENESISCTL)' emulator test --suite conformance \
	  $(SS_PROFILES:%=--app '$(CURDIR)/$(SS)/tests/emulator/%.ini') \
	  --suite-file '$(CURDIR)/$(SS)/tests/emulator/suite.py' --build '$(abspath $(BUILD))'

clean:
	rm -rf $(BUILD)

include apps.mk
