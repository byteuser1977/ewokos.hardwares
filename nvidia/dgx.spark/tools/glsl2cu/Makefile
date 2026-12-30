# Host-side GB10 GLSL -> CUDA C -> sm_121a cubin generator.
# Links the shared pglcompiler Mesa NIR frontend prebuilt for the host by
# projects/kudacc (bin/nv-host).  Needs clang/clang++ and a local nvcc
# (NVCC=..., default nvcc) when building cubins.
ROOT      ?= $(abspath $(CURDIR)/../../../..)
FE        := $(ROOT)/projects/opengl/libs/gles/pglcompiler
NVCOMP    := $(ROOT)/hardwares/nvidia/orin.nano/system/libs/nvcompiler
NVOUT     ?= $(ROOT)/projects/kudacc/bin/nv-host
HOST_CXX  ?= clang++
INC := -I$(FE)/include -I$(FE)/mesa/include -I$(FE)/mesa/src \
 -I$(FE)/mesa/src/compiler -I$(FE)/mesa/src/compiler/glsl \
 -I$(FE)/mesa/src/compiler/nir -I$(FE)/mesa/src/mesa \
 -I$(FE)/mesa/src/mesa/main -I$(FE)/mesa/src/util \
 -I$(NVCOMP) -I$(NVCOMP)/port -I$(NVCOMP)/tests/host/host_inc
FLAGS := $(INC) -include $(NVCOMP)/tests/host/host_config.h \
 -O2 -DNDEBUG -D_GNU_SOURCE -w -std=gnu++17

all: nir2cu vkfsgen vkclgen vkgeomgen clc2glsl

nir2cu: nir2cu.cpp
	$(HOST_CXX) $(FLAGS) $< $(NVOUT)/host_support.o $(NVOUT)/libfrontend.a $(NVOUT)/libbackend.a -lm -lpthread -o $@

VKSPIRV := $(ROOT)/projects/vulkan/libs/vulkan/src/spirv
VKTUNER := $(ROOT)/projects/3dapps/vulkan/vktuner
VKTEST := $(ROOT)/projects/vulkan/bin/vktest
VKMATRIX := $(ROOT)/projects/3dapps/vulkan/vkmatrix
VKTEAPOT := $(ROOT)/projects/3dapps/vulkan/vkteapot
VKMATRIX := $(ROOT)/projects/3dapps/vulkan/vkmatrix

vkfsgen: vkfsgen.cpp $(VKSPIRV)/spirv_parse.c $(VKSPIRV)/spirv_interp.c $(VKSPIRV)/spirv_to_glsl.c $(VKTUNER)/vktuner_spirv.h
	$(HOST_CXX) -O2 -std=c++17 -w -I$(VKSPIRV) -I$(VKTUNER) $< $(VKSPIRV)/spirv_parse.c $(VKSPIRV)/spirv_interp.c $(VKSPIRV)/spirv_to_glsl.c -lm -o $@

vkclgen: vkclgen.cpp $(VKSPIRV)/spirv_parse.c $(VKSPIRV)/spirv_interp.c $(VKSPIRV)/spirv_to_glsl.c $(VKTEST)/vktest_spirv.h $(VKMATRIX)/vkmatrix_spirv.h
	$(HOST_CXX) -O2 -std=c++17 -w -I$(VKSPIRV) -I$(VKTEST) -I$(VKMATRIX) $< $(VKSPIRV)/spirv_parse.c $(VKSPIRV)/spirv_interp.c $(VKSPIRV)/spirv_to_glsl.c -lm -o $@

vkgeomgen: vkgeomgen.cpp $(VKSPIRV)/spirv_parse.c $(VKSPIRV)/spirv_interp.c $(VKSPIRV)/spirv_to_glsl.c $(VKTEAPOT)/vkteapot_spirv.h $(VKMATRIX)/vkmatrix_spirv.h
	$(HOST_CXX) -O2 -std=c++17 -w -I$(VKSPIRV) -I$(VKTEAPOT) -I$(VKMATRIX) $< $(VKSPIRV)/spirv_parse.c $(VKSPIRV)/spirv_interp.c $(VKSPIRV)/spirv_to_glsl.c -lm -o $@

OPENCL := $(ROOT)/projects/opencl
CLC_SRCS := $(OPENCL)/libs/opencl/src/clc/clc_lex.c \
 $(OPENCL)/libs/opencl/src/clc/clc_parse.c \
 $(OPENCL)/libs/opencl/src/clc/clc_types.c \
 $(OPENCL)/libs/opencl/src/clc/clc_builtins.c \
 $(OPENCL)/libs/opencl/src/clc/clc_builtin_impl.c \
 $(OPENCL)/libs/opencl/src/gpu/clc_to_glsl.c
HOST_CC ?= clang
CLC_INC := -I$(OPENCL)/include -I$(OPENCL)/libs/opencl/src \
 -I$(OPENCL)/libs/opencl/src/clc -I$(OPENCL)/libs/opencl/src/gpu

clc2glsl: clc2glsl.c $(CLC_SRCS)
	$(HOST_CC) -std=c99 -O2 -w $(CLC_INC) $< $(CLC_SRCS) -o $@

clean:
	rm -f nir2cu vkfsgen vkclgen vkgeomgen clc2glsl
