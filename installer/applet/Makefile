# installer - OpenDH on-device USB update applet.
#   make [OPENDH_CC=...]   -> out/installer (i686 MeeGo, head-unit ABI)
#   make test              -> host core tests (no target compiler needed)
#
# The target build needs a compiler for the head unit (32-bit x86, glibc 2.15 or
# older) with X11, Xft/fontconfig/freetype, EGL and OpenGL ES 2.0 headers/libraries,
# as the CarPlay and screensaver builds do. Set OPENDH_CC or CC, or use the root
# target `make installer-applet OPENDH_DEVKIT=/path/to/DevKit`.
#
# The App Kit files used by the applet are copied under shared/. Host tests compile
# only the pure C logic and need no X11 headers.

OUT     ?= out
KIT     ?= shared
CC      := $(if $(OPENDH_CC),$(OPENDH_CC),cc)
CFLAGS  ?= -std=gnu99 -Wall -Wextra -Werror -O2 -fno-stack-protector
INCLUDE := -I src -I $(KIT)
LDLIBS  ?= -lX11 -lXft -lXrender -lfontconfig -lfreetype -lEGL -lGLESv2 -lrt -lm

SRC := src/main.c src/installer_core.c src/gdh_proc.c \
       $(KIT)/odh_app.c $(KIT)/odh_guard.c $(KIT)/odh_input.c $(KIT)/odh_gl.c
HDRS := $(wildcard src/*.h $(KIT)/*.h)

HOSTCC      ?= cc
HOST_CFLAGS := -std=gnu99 -Wall -Wextra -Werror -O2 -I src

all: $(OUT)/installer

$(OUT)/installer: $(SRC) $(HDRS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDE) $(SRC) $(LDLIBS) -o $@

$(OUT)/test_core: tests/test_core.c src/installer_core.c src/installer_core.h
	@mkdir -p $(OUT)
	$(HOSTCC) $(HOST_CFLAGS) tests/test_core.c src/installer_core.c -o $@

test: $(OUT)/test_core
	@$(OUT)/test_core

clean:
	rm -rf $(OUT)

.PHONY: all test clean
