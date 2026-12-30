export HW=macbookpro.m4
export ARCH=aarch64
export ARCH_VER=v8

# Absolute path of this machine's system tree (for shared header lookups).
MAKEINC_DIR := $(dir $(lastword $(MAKEFILE_LIST)))
ifeq ($(ewokos),)
ewokos := $(shell cd $(MAKEINC_DIR)/../../../.. && pwd)
endif

SYS_ROOT_DIR = ${ewokos}/system

SDK_DIR = $(SYS_ROOT_DIR)/build_$(ARCH)/$(HW)
LDFLAGS += -L $(SDK_DIR)/lib
CFLAGS += -I include -I $(SDK_DIR)/include -I $(MAKEINC_DIR)/../include
CXXFLAGS += -I include -I $(SDK_DIR)/include -I $(MAKEINC_DIR)/../include

export BSP_LFLAGS = -lbsp -lagx

# portablegl GPU path: fixed geometry and fullscreen compute kernels are
# precompiled into libagx; libs/m4pglc maps GLSL sources to the embedded
# Apple9 kernels.
export PGL_G3D=yes
export PGL_G3D_FRONTEND=no
PGL_G3D_COMPILER_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))libs/m4pglc
export PGL_G3D_COMPILER_DIR

# Shared-project capability hooks (platform-agnostic; projects/ carries no
# macbookpro.m4 board-name branches).  The Apple9 GPU image and kllm/llm
# transport are the same as the T8132 baseline, so declare them as board
# capabilities instead of matching HW names in shared makefiles.
BOARD_SYS_DIR := $(patsubst %/,%,$(abspath $(MAKEINC_DIR)))
export BOARD_KUDA_LIB_DIR = $(BOARD_SYS_DIR)/libs/kuda
export BOARD_KLLM_SHARED_OPS = 1
export BOARD_KLLM_GPU_LIBS = -lkudabsp -lg2dclient
export BOARD_LLM_GPU_LIBS = -lkudabsp -lg2dclient
