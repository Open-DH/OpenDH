# installer - OpenDH on-device update applet.
#   make test              -> host core tests (no target compiler needed)
# The head-unit program is built from the repository root: `make installer-applet
# OPENDH_DEVKIT=/path/to/DevKit`. It uses kit/, apps/look and apps/manager.

OUT     ?= out

HOSTCC      ?= cc
HOST_CFLAGS := -std=gnu99 -Wall -Wextra -Werror -O2 -I src

all: test

$(OUT)/test_core: tests/test_core.c src/installer_core.c src/installer_core.h
	@mkdir -p $(OUT)
	$(HOSTCC) $(HOST_CFLAGS) tests/test_core.c src/installer_core.c -o $@

test: $(OUT)/test_core
	@$(OUT)/test_core

clean:
	rm -rf $(OUT)

.PHONY: all test clean
