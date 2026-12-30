CC ?= gcc
ALLOC := ../../allocator
CFLAGS ?= -O2 -g -Wall -Wextra
SOURCE = $(if $(filter 1,$(SINGLE_NODE)),single.c,regression.c)
.PHONY: check clean
check:
	$(MAKE) -C $(ALLOC) DIRECT_LINK=1
	$(CC) $(CFLAGS) -I$(ALLOC) $(SOURCE) $(ALLOC)/libaepmalloc.a -latomic -pthread -o regression
	./regression
clean:
	rm -f regression
