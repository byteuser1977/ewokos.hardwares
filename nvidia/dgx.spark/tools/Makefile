# Host-side DGX Spark board tools.  The Python and shell helpers run
# directly; glsl2cu holds optional host converters built from projects
# sources (run `build.sh kudacc` first to populate projects/kudacc/bin/nv-host).
ROOT ?= $(abspath ../../../..)

all: glsl2cu

glsl2cu:
	$(MAKE) -C glsl2cu ROOT=$(ROOT)

check:
	python3 -m py_compile read-log.py check-boot-log.py
	sh -n install-esp.sh

clean:
	$(MAKE) -C glsl2cu clean
	rm -rf __pycache__

.PHONY: all glsl2cu check clean
