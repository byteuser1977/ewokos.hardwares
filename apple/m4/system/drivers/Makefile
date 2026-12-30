all: ttyd net powerd displayd wlan soundd avdd
	@echo "drivers done."

ttyd:
	@$(MAKE) -C ttyd

net:
	@$(MAKE) -C net

powerd:
	@$(MAKE) -C powerd

displayd:
	@$(MAKE) -C displayd

wlan:
	@$(MAKE) -C wlan

soundd:
	@$(MAKE) -C m4soundd

avdd:
	@$(MAKE) -C m4avdd

clean:
	@$(MAKE) -C ttyd clean
	@$(MAKE) -C net clean
	@$(MAKE) -C powerd clean
	@$(MAKE) -C displayd clean
	@$(MAKE) -C wlan clean
	@$(MAKE) -C m4soundd clean
	@$(MAKE) -C m4avdd clean

.PHONY: all ttyd net powerd displayd wlan soundd avdd clean
