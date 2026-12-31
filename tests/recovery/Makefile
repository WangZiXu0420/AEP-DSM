A := ../../allocator
include $(A)/sources.mk
OPT ?= -O3
AEP ?= 0
DIRECT_LINK ?= 1
MODE ?= $(if $(filter 1,$(AEP)),aep-sim,$(if $(filter 1,$(DIRECT_LINK)),direct,native))
CFLAGS ?= -g -Wall -Wextra
FLAGS = -mcmodel=medium $(CPPFLAGS) $(CFLAGS) $(OPT) $(ALLOCATOR_DEFS) -I$(A) -I../aep_dsm_client -DFIG13_MODE='"$(MODE)"'
LDLIBS += -pthread -latomic
OUT ?= .
ifeq ($(SINGLE_NODE),1)
DRIVER := single.c
RECLAIM := ../regression/single.c
else
FLAGS += -DTOTAL_CHUNK_NUMBER=8 -DAEP_RECOVERY_BENCH
DRIVER := aep.c
RECLAIM := reclaim.c
endif
D := $(OUT)/.build/$(MODE)
OBJS := $(addprefix $(D)/,$(ALLOCATOR_SRC:.c=.o))
.PHONY: all check clean FORCE
all: $(OUT)/aep
ifeq ($(MODE),aep-sim)
$(info Figure 13: CONFIG_AEP simulation on DRAM, no kernel shadow entry or DAX)
endif
ifeq ($(MODE),direct)
FLAGS += -DAEP_DSM_DIRECT_LINK
LDINPUT = $(D)/libaepmalloc.a
LINK = $(LDINPUT)
else ifeq ($(MODE),native)
FLAGS += -DAEP_DSM_EMBEDDED
LDINPUT = $(OBJS)
LINK = $(LDINPUT)
else ifeq ($(MODE),shared)
FLAGS += -DAEP_DSM_EMBEDDED -fPIC
LDINPUT = $(OUT)/libaep-fig13.so
LINK = -L$(OUT) -laep-fig13 -Wl,-rpath,'$$ORIGIN'
else ifeq ($(MODE),aep-sim)
FLAGS += -DAEP_DSM_EMBEDDED -DCONFIG_AEP
LDINPUT = $(OBJS)
LINK = $(LDINPUT)
else
$(error Supported modes are native, direct, shared and aep-sim)
endif

$(D)/flags: FORCE
	@mkdir -p $(D)
	@printf "%s\n" "$(CC) $(CFLAGS) $(CPPFLAGS) $(OPT) $(MODE) $(LDFLAGS) $(SINGLE_NODE) $(ALLOCATOR_DEFS)" > $@.tmp
	@cmp -s $@.tmp $@ || mv -f $@.tmp $@
	@rm -f $@.tmp

$(D)/%.o: $(A)/%.c $(D)/flags $(wildcard $(A)/*.h) Makefile $(A)/sources.mk
	$(CC) $(FLAGS) -c $< -o $@
$(D)/libaepmalloc.a: $(OBJS)
	$(RM) $@
	$(AR) rcs $@ $^
$(OUT)/libaep-fig13.so: $(OBJS)
	$(CC) $(OPT) $(LDFLAGS) -shared -o $@ $^ $(LDLIBS)
$(OUT)/aep: $(DRIVER) common.h bench_memory.h $(LDINPUT) FORCE
	$(CC) $(FLAGS) $(LDFLAGS) $< $(LINK) $(LDLIBS) -o $@
$(OUT)/reclaim: $(RECLAIM) $(LDINPUT) FORCE
	$(CC) $(FLAGS) -UNDEBUG $(LDFLAGS) $< $(LINK) $(LDLIBS) -o $@
ifeq ($(SINGLE_NODE),0)
.PHONY: peers timeline ratios
peers:
	bash build-peers.sh "$(OUT)"
timeline: all peers
	python3 run.py --system all --runs $(or $(RUNS),5) --bin-dir "$(OUT)" --out "$(OUT)/runs/timeline"
	python3 plot.py "$(OUT)/runs/timeline" "$(OUT)/runs/timeline"
ratios: all peers
	python3 ratios.py --runs $(or $(RUNS),1) --bin-dir "$(OUT)" --out "$(OUT)/runs/ratios"
endif
check: $(OUT)/aep $(OUT)/reclaim
	$(OUT)/reclaim
	python3 run.py --runs 1 --bin-dir $(OUT) --out $(OUT)/runs
clean:
	rm -f $(OUT)/aep $(OUT)/reclaim $(OUT)/libaep-fig13.so $(OUT)/cxl $(OUT)/lightning
	rm -f -- $(OBJS) $(D)/libaepmalloc.a $(D)/flags $(D)/flags.tmp
