CC ?= gcc
A := ../../allocator
FLAGS := -O2 -g -Wall -Wextra -I$(A)
SOURCE = $(if $(filter 1,$(SINGLE_NODE)),single.c,fault.c)
.PHONY: check clean
check:
	$(MAKE) -C $(A) DIRECT_LINK=1
	$(CC) $(FLAGS) $(SOURCE) $(A)/libaepmalloc.a -latomic -pthread -o fault
	./fault
cost: cost.c
	$(CC) $(FLAGS) -O3 $< -o $@
clean:
	rm -f fault cost
