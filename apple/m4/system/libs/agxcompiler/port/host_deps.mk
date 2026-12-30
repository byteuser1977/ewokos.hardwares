# Included after the agxcompiler Makefile in host-oracle mode so OBJS is the
# same source list (mirrors raspi5 kuda tools/host_deps.mk).
$(OBJS): $(HOST_SHADER_DIR)/host_config.h $(HOST_SHADER_DIR)/host_deps.mk
-include $(OBJS:.o=.d)