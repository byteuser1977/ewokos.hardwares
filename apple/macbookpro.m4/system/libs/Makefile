all: agx bsp kuda
	@echo "all done."

agx:
	@$(MAKE) -C agx

bsp: agx
	@$(MAKE) -C bsp

# kuda BSP links libagx (staged above) and builds the ops.m4 image with the
# host kudacc-m4 tool.
kuda: agx
	@$(MAKE) -C kuda

clean:
	@$(MAKE) -C agx clean
	@$(MAKE) -C bsp clean
	@$(MAKE) -C kuda clean

.PHONY: all agx bsp kuda clean
