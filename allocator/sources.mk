SINGLE_NODE ?= 0
ifeq ($(SINGLE_NODE),1)
ALLOCATOR_SRC = aep-malloc.c single.c
ALLOCATOR_DEFS = -DAEP_SINGLE_NODE
else ifeq ($(SINGLE_NODE),0)
ALLOCATOR_SRC = topo.c aep-malloc.c init.c \
		level-1-alloc.c level-1-ref.c level-2-alloc.c \
		level-2-global.c level-2-ref.c mailbox.c page-queue.c \
		transfer-level-1.c transfer-level-2.c recovery.c
else
$(error SINGLE_NODE must be 0 or 1)
endif
