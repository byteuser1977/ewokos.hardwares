include ../make.inc
SYS_DIR=$(ewokos)/system

BASIC_DIRS = uartd fbdisplayd wlan tempd rtcd powerd rngd zerod fulld watchdogd kmsgd ethd btusbd ext4fsd hdad

all: basic
	@echo "all done."

basic: $(BASIC_DIRS) btd
	@echo "drivers done."

$(BASIC_DIRS):
	@$(MAKE) -C $@

btd:
	@$(MAKE) -C $(SYS_DIR)/gui/drivers/btd ARCH=$(ARCH) HW=$(HW) BSP_LFLAGS="-lbsp"

clean:
	@for dir in $(BASIC_DIRS); do \
		$(MAKE) -C $$dir clean; \
	done
	@$(MAKE) -C $(SYS_DIR)/gui/drivers/btd ARCH=$(ARCH) HW=$(HW) clean

.PHONY: all basic clean btd $(BASIC_DIRS)
