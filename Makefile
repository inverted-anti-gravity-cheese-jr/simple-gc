CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -g
LIB     = libsimplegc.so
LIB_OBJ = heap.o gc.o

myapp: main.o $(LIB)
	$(CC) $(CFLAGS) -o $@ main.o -ldl

$(LIB): $(LIB_OBJ)
	$(CC) $(CFLAGS) -shared -o $@ $(LIB_OBJ)

main.o: main.c types.h heap.h gc.h
heap.o: heap.c types.h heap.h gc.h
gc.o:   gc.c types.h heap.h gc.h

# Library objects need position-independent code.
heap.o gc.o: %.o: %.c
	$(CC) $(CFLAGS) -fPIC -c $< -o $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

# Build with sanitizers and run the test, to catch memory errors.
# Both the test and the library are instrumented; the test loads the
# sanitized library by passing its path as the first argument.
check: main.c heap.c gc.c types.h heap.h gc.h
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fPIC -shared -o libsimplegc_san.so heap.c gc.c
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o myapp_san main.c -ldl
	./myapp_san ./libsimplegc_san.so

clean:
	rm -f myapp myapp_san $(LIB) libsimplegc_san.so *.o

.PHONY: check clean
