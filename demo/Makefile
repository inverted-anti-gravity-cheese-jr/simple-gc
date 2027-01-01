# Demo game for libsimplegc.  Builds ./game, linked against the
# libsimplegc.so built in the parent directory (found at runtime via
# the $ORIGIN/.. rpath, so ./game works from this directory).
#
#   make            build ./game
#   ./game          run (WSAD + mouse, TAB = heap visualization)
#   make check      build with sanitizers and run a short automated
#                   session (needs a working display)
#
# raylib is expected in ~/.local, same as the parent Makefile.

CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -g -I..
PKGCONFIG_PATH := $(HOME)/.local/lib/pkgconfig:$(PKG_CONFIG_PATH)
RAYLIB_CFLAGS := $(shell PKG_CONFIG_PATH="$(PKGCONFIG_PATH)" pkg-config --cflags raylib 2>/dev/null)
RAYLIB_LIBS   := $(shell PKG_CONFIG_PATH="$(PKGCONFIG_PATH)" pkg-config --libs raylib 2>/dev/null)
ifeq ($(strip $(RAYLIB_LIBS)),)
RAYLIB_LIBS   := -L$(HOME)/.local/lib -lraylib -lGL -lm -lpthread -ldl -lrt -lX11
endif

game: game.c ../libsimplegc.so
	$(CC) $(CFLAGS) $(RAYLIB_CFLAGS) -o $@ game.c -L.. -lsimplegc -Wl,-rpath,'$$ORIGIN/..' $(RAYLIB_LIBS)

../libsimplegc.so: ../heap.c ../gc.c ../heap.h ../gc.h ../types.h
	$(MAKE) -C .. libsimplegc.so

# Sanitizer build + short automated run.  The sanitized library is
# built here directly (the parent Makefile only builds it inside its
# own `check` recipe).
check: game.c ../libsimplegc_san.so
	$(CC) $(CFLAGS) $(RAYLIB_CFLAGS) -fsanitize=address,undefined -o game_san game.c \
	    -L.. -lsimplegc_san -Wl,-rpath,'$$ORIGIN/..' $(RAYLIB_LIBS)
	./game_san --frames 300 --gc-limit 32 --screenshot check.png

../libsimplegc_san.so: ../heap.c ../gc.c ../heap.h ../gc.h ../types.h
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fPIC -shared -o $@ ../heap.c ../gc.c

clean:
	rm -f game game_san

.PHONY: check clean
