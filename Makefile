CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -g
OBJ     = main.o heap.o gc.o

myapp: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ)

main.o: main.c types.h heap.h gc.h
heap.o: heap.c types.h heap.h gc.h
gc.o:   gc.c types.h heap.h gc.h

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

# Build with sanitizers and run the test, to catch memory errors.
check: main.c heap.c gc.c types.h heap.h gc.h
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o myapp_san main.c heap.c gc.c
	./myapp_san

clean:
	rm -f myapp myapp_san $(OBJ)

.PHONY: check clean
