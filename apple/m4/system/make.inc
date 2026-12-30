export HW=m4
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

# portablegl GPU path: fixed geometry/fullscreen kernels map to the Apple9
# kernels precompiled into libagx; any other GLSL compute source (the Vulkan
# GPU backend) is compiled for real by the shared FE + libs/agxcompiler,
# merged into the m4pglc backend archive.
export PGL_G3D=yes
export PGL_G3D_FRONTEND=yes
PGL_G3D_COMPILER_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))libs/m4pglc
export PGL_G3D_COMPILER_DIR
