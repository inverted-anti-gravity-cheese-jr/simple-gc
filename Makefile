CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -g
LIB     = libsimplegc.so
LIB_OBJ = heap.o gc.o

# raylib is expected in ~/.local (built from source with
# `make -C src install PREFIX=$HOME/.local` in the raylib repo).
# Building raylib needs these X11 dev packages:
#   sudo apt install libxcursor-dev libxrandr-dev libxinerama-dev libxi-dev
PKGCONFIG_PATH := $(HOME)/.local/lib/pkgconfig:$(PKG_CONFIG_PATH)
RAYLIB_CFLAGS := $(shell PKG_CONFIG_PATH="$(PKGCONFIG_PATH)" pkg-config --cflags raylib 2>/dev/null)
RAYLIB_LIBS   := $(shell PKG_CONFIG_PATH="$(PKGCONFIG_PATH)" pkg-config --libs raylib 2>/dev/null)
ifeq ($(strip $(RAYLIB_LIBS)),)
RAYLIB_LIBS   := -L$(HOME)/.local/lib -lraylib -lGL -lm -lpthread -ldl -lrt -lX11
endif

myapp: main.o $(LIB)
	$(CC) $(CFLAGS) -o $@ main.o -ldl $(RAYLIB_LIBS)

$(LIB): $(LIB_OBJ)
	$(CC) $(CFLAGS) -shared -o $@ $(LIB_OBJ)

main.o: main.c types.h heap.h gc.h
	$(CC) $(CFLAGS) $(RAYLIB_CFLAGS) -c $< -o $@

heap.o: heap.c types.h heap.h gc.h
gc.o:   gc.c types.h heap.h gc.h

# Library objects need position-independent code.
heap.o gc.o: %.o: %.c
	$(CC) $(CFLAGS) -fPIC -c $< -o $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

# Build with sanitizers and run the console test (--once, no window),
# to catch memory errors. Both the test and the library are instrumented;
# the test loads the sanitized library passed as the last argument.
check: main.c heap.c gc.c types.h heap.h gc.h
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fPIC -shared -o libsimplegc_san.so heap.c gc.c
	$(CC) $(CFLAGS) $(RAYLIB_CFLAGS) -fsanitize=address,undefined -o myapp_san main.c -ldl $(RAYLIB_LIBS)
	./myapp_san --once ./libsimplegc_san.so

clean:
	rm -f myapp myapp_san $(LIB) libsimplegc_san.so *.o

.PHONY: check clean
