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
        xtest_forward uinput_relay mic mic_mix voice_out mic_clock
ADPT := cpc200_usb cpc200_session
OBJS := $(SRC:%=$(BUILD)/obj/%.o) $(ADPT:%=$(BUILD)/obj/%.o)
HDRS := $(wildcard carplay/src/*.h carplay/adapter/*.h)

.PHONY: all help doctor host-test emulator-test docs-check check-abi clean
all: $(APP)

help:
	@echo "make host-test                      unit tests on this computer"
	@echo "make doctor     [OPENDH_DEVKIT=DIR] what is missing for each step"
	@echo "make            OPENDH_DEVKIT=DIR   build $(APP) for the head unit"
	@echo "make check-abi  OPENDH_DEVKIT=DIR   build, then check it against the head unit's ABI"
	@echo "make emulator-test OPENDH_DEVKIT=DIR  build, then the CarPlay suite in the DevKit's emulator"
	@echo "make clean                          remove $(BUILD)/"

doctor:
	@OPENDH_CC='$(OPENDH_CC)' OPENDH_DEVKIT='$(OPENDH_DEVKIT)' $(PYTHON) tools/doctor.py

host-test:
	$(PYTHON) carplay/tests/run.py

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

docs-check:
	$(PYTHON) tools/check_docs.py

check-abi: $(APP)
	@test -n '$(GENESISCTL)' || { echo "check-abi needs OPENDH_DEVKIT=DIR"; exit 2; }
	'$(GENESISCTL)' sdk check $(APP)

# Needs the DevKit's emulator, prepared once with your own firmware files.
emulator-test: $(APP)
	@test -n '$(GENESISCTL)' || { echo "emulator-test needs OPENDH_DEVKIT=DIR"; exit 2; }
	'$(GENESISCTL)' emulator test --suite-file '$(CURDIR)/carplay/tests/emulator/suite.py' --build '$(abspath $(BUILD))'

clean:
	rm -rf $(BUILD)
