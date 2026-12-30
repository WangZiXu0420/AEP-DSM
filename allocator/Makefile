#/mnt/musl-for-directfs/obj/musl-gcc -g -nostartfiles -static -o fdlhelper fdlhelper.c -Wl,-T,custom.ld -e my_entry_point -mcmodel=medium -Wl,--no-relax
#../musl-for-aep/obj/musl-gcc
#-nostartfiles -static -Wl,-T,custom.ld -e my_entry_point -Wl,--no-relax

AEP ?= 0
DIRECT_LINK ?= 0
OPT ?= -O2

ifeq "$(AEP)" "1"
CC = ../musl-for-aep/obj/musl-gcc
LDFLAGS = -nostartfiles -static -Wl,-T,custom.ld -e my_entry_point -Wl,--no-relax
MODE_FLAGS = -DCONFIG_AEP
TARGET = aep-malloc
else
CC = gcc
LDFLAGS = -Wl,--no-relax
MODE_FLAGS =
ifeq "$(DIRECT_LINK)" "1"
TARGET = libaepmalloc.a
MODE_FLAGS += -DAEP_DSM_DIRECT_LINK
else
TARGET = aep-malloc
endif
endif

CFLAGS ?= -g
BUILD_FLAGS = -mcmodel=medium $(CPPFLAGS) $(CFLAGS) $(OPT) $(MODE_FLAGS) $(ALLOCATOR_DEFS)
LIBS = -latomic -lpthread
include sources.mk
HEADERS = single.h topo.h aeplib.h cxlmalloc-nodelevel.h init.h malloc-clientlevel.h tool.h recovery.h dram.h
SRC = $(ALLOCATOR_SRC)

ifeq "$(AEP)$(DIRECT_LINK)" "00"
SRC += test.c
HEADERS += test.h
endif

ifeq "$(AEP)" "1"
OBJ = $(ALLOCATOR_SRC:.c=.protected.o)
else ifeq "$(DIRECT_LINK)" "1"
OBJ = $(ALLOCATOR_SRC:.c=.direct.o)
ALLOCATOR_OBJ = $(OBJ)
else
OBJ = $(SRC:.c=.o)
ALLOCATOR_OBJ = $(ALLOCATOR_SRC:.c=.o)
endif

all: $(TARGET)

aep-malloc: $(OBJ) FORCE
	$(CC) $(BUILD_FLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LIBS)

libaepmalloc.a: $(ALLOCATOR_OBJ)
	$(RM) $@
	$(AR) rcs $@ $^

%.o: %.c $(HEADERS) sources.mk Makefile .build-flags
	$(CC) $(BUILD_FLAGS) -c $<

%.protected.o: %.c $(HEADERS) sources.mk Makefile .build-flags
	$(CC) $(BUILD_FLAGS) -c $< -o $@

%.direct.o: %.c $(HEADERS) sources.mk Makefile .build-flags
	$(CC) $(BUILD_FLAGS) -c $< -o $@

# A different compiler, optimization or ABI must rebuild the objects.
.build-flags: FORCE
	@printf '%s\n' '$(CC) $(BUILD_FLAGS)' > $@.tmp
	@cmp -s $@.tmp $@ || mv -f $@.tmp $@
	@rm -f $@.tmp

clean:
	rm -f aep-malloc libaepmalloc.a *.o *.direct.o .build-flags .build-flags.tmp

FORCE:
.PHONY: all clean FORCE





