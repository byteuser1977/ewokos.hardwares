include ../make.inc
SYS_DIR = $(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs
LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include -I ../include -I ../../include

EXTRA_TOOLS = tempchk timechk powerchk nvmesmart usbprobe usbinit rtl8127probe \
	btchk randchk freqchk cpufreq cpufreqd zerchk wdtchk kmsgchk clprobe hdaprobe fatchk ext4probe hostchk memchk nvbench hdachk llmchk kllmchk
TOOL_OBJS = $(ARCH)/netprobe.o $(ARCH)/boot-watchdog.o $(ARCH)/boot-logd.o \
	$(ARCH)/nvmeprobe.o $(ARCH)/pciprobe.o $(ARCH)/gpuprobe.o $(ARCH)/gspboot.o $(ARCH)/gputest.o $(ARCH)/pgltest.o $(ARCH)/fsbench.o $(ARCH)/netchk.o \
	$(addprefix $(ARCH)/,$(addsuffix .o,$(EXTRA_TOOLS))) $(ARCH)/g2dcheck.o $(ARCH)/gpudiag.o
TOOLS = $(TARGET_DIR)/bin/netprobe $(TARGET_DIR)/bin/boot-watchdog $(TARGET_DIR)/bin/boot-logd \
	$(TARGET_DIR)/bin/nvmeprobe $(TARGET_DIR)/bin/pciprobe $(TARGET_DIR)/bin/gpuprobe $(TARGET_DIR)/bin/gspboot $(TARGET_DIR)/bin/gputest $(TARGET_DIR)/bin/pgltest $(TARGET_DIR)/bin/fsbench $(TARGET_DIR)/bin/netchk \
	$(addprefix $(TARGET_DIR)/bin/,$(EXTRA_TOOLS)) $(TARGET_DIR)/bin/g2dcheck $(TARGET_DIR)/bin/gpudiag

all: $(TOOLS)

$(TARGET_DIR)/bin/netprobe: $(ARCH)/netprobe.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/netprobe.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/boot-watchdog: $(ARCH)/boot-watchdog.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/boot-watchdog.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/boot-logd: $(ARCH)/boot-logd.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/boot-logd.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/nvmeprobe: $(ARCH)/nvmeprobe.o $(SDK_DIR)/lib/libewoksys.a $(SDK_DIR)/lib/libbsp.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/nvmeprobe.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/pciprobe: $(ARCH)/pciprobe.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/pciprobe.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/gpuprobe: $(ARCH)/gpuprobe.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/gpuprobe.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/gspboot: $(ARCH)/gspboot.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/gspboot.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/gputest: $(ARCH)/gputest.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/gputest.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/pgltest: $(ARCH)/pgltest.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/pgltest.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/fsbench: $(ARCH)/fsbench.o $(SDK_DIR)/lib/libewoksys.a $(SDK_DIR)/lib/libbsp.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/fsbench.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/netchk: $(ARCH)/netchk.o $(SDK_DIR)/lib/libewoksys.a $(SDK_DIR)/lib/libsocket.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/netchk.o -o $@ $(LDFLAGS) -lsocket $(EWOK_LIBC)

$(TARGET_DIR)/bin/g2dcheck: $(ARCH)/g2dcheck.o $(SDK_DIR)/lib/libewoksys.a $(SDK_DIR)/lib/libg2dclient.a $(SDK_DIR)/lib/libgraph.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/g2dcheck.o -o $@ $(LDFLAGS) -lg2dclient -lgraph $(BSP_LFLAGS) $(EWOK_LIBC)

$(TARGET_DIR)/bin/gpudiag: $(ARCH)/gpudiag.o $(SDK_DIR)/lib/libewoksys.a $(SDK_DIR)/lib/libbsp.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/gpudiag.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)


EXTRA_BINS = $(addprefix $(TARGET_DIR)/bin/,$(EXTRA_TOOLS))

$(EXTRA_BINS): $(TARGET_DIR)/bin/%: $(ARCH)/%.o $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(ARCH)/$*.o -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

clean:
	rm -f $(TOOL_OBJS) $(TOOLS)

.PHONY: all clean
