all: bsp kuda
	@echo "all done."

bsp:
	@$(MAKE) -C bsp

kuda:
	@$(MAKE) -C kuda

clean:
	@$(MAKE) -C bsp clean
	@$(MAKE) -C kuda clean

.PHONY: all bsp kuda clean
