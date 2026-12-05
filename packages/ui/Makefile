LVGL_DIR  ?= /tmp/opencode/sogou-e1-build/lvgl
BUILD_DIR ?= build/aarch64
OUT_ROOT  ?= /tmp/opencode/sogou-e1-build/out
SHELL_BIN ?= $(OUT_ROOT)/sogou-m3-ui
LIBM3_SO  ?= $(OUT_ROOT)/lib/libsogou_m3.so
APPS_OUT  ?= $(OUT_ROOT)/apps
FEEDBACK_BIN ?= $(OUT_ROOT)/sogou-led-haptic
RPATH_DIR ?= /opt/sogou/lib
CC        ?= aarch64-unknown-linux-gnu-gcc
APPS      ?= recorder library bt-mic settings presenter

EXTRA_CPPFLAGS ?=
EXTRA_CFLAGS ?=
CPPFLAGS  := -D_GNU_SOURCE -DLV_CONF_INCLUDE_SIMPLE -I. -Iinclude -Ilibm3 -Isystemui -I$(LVGL_DIR) $(EXTRA_CPPFLAGS)
ifneq ($(findstring aarch64,$(notdir $(CC))),)
TARGET_CFLAGS := -march=armv8-a+crc+crypto -mtune=cortex-a35 -O3 -flto
TARGET_LDFLAGS := -flto -Werror
else
TARGET_CFLAGS := -Os
TARGET_LDFLAGS :=
endif
CFLAGS_COMMON := -std=c11 $(TARGET_CFLAGS) -g0 -fPIC -fno-math-errno -ffunction-sections -fdata-sections -Wall -Wextra $(EXTRA_CFLAGS)
CFLAGS_STRICT := $(CFLAGS_COMMON) -Werror
# LVGL's release allocator assertions leave txt_tot_i intentionally unused.
# Keep this vendor-only diagnostic exception out of our strict application C.
CFLAGS_LVGL := $(CFLAGS_COMMON) -Wno-unused-but-set-variable -Werror
EXTRA_LDFLAGS ?=

LIBM3_SRC := libm3/m3_theme.c libm3/hw_hal.c libm3/font_cjk.c
LV_SRC    := $(shell find $(LVGL_DIR)/src -name '*.c' | sort)
SYSUI_SRC := systemui/main.c systemui/shell_screens.c systemui/boot_anim.c

LIBM3_OBJ := $(patsubst libm3/%.c,$(BUILD_DIR)/libm3/%.o,$(LIBM3_SRC))
LV_OBJ    := $(patsubst $(LVGL_DIR)/src/%.c,$(BUILD_DIR)/lvgl/%.o,$(LV_SRC))
SYSUI_OBJ := $(patsubst systemui/%.c,$(BUILD_DIR)/systemui/%.o,$(SYSUI_SRC))

APP_SOS   := $(foreach a,$(APPS),$(APPS_OUT)/$(a)/app.so)
APP_MANS  := $(foreach a,$(APPS),$(APPS_OUT)/$(a)/manifest.json)

.PHONY: all libm3 systemui apps app clean

all: libm3 systemui apps $(FEEDBACK_BIN)

# Standalone early-boot/shutdown frontend to the same direct C hardware control.
$(FEEDBACK_BIN): libm3/hw_hal.c include/sogou_app_sdk.h lv_conf.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS_STRICT) -DSOGOU_FEEDBACK_TOOL $< \
	  -Wl,--gc-sections -Wl,-rpath,$(RPATH_DIR) $(TARGET_LDFLAGS) $(EXTRA_LDFLAGS) -lm -pthread -o $@

libm3: $(LIBM3_SO)

systemui: $(SHELL_BIN)

apps: $(APP_SOS) $(APP_MANS)

# Single-app independent rebuild target: make app APP=recorder
app:
	@if [ -z "$(APP)" ]; then echo "ERROR: pass APP=<id>" >&2; exit 2; fi
	@$(MAKE) --no-print-directory $(APPS_OUT)/$(APP)/app.so $(APPS_OUT)/$(APP)/manifest.json

$(LIBM3_SO): $(LIBM3_OBJ) $(LV_OBJ)
	@mkdir -p $(dir $@)
	$(CC) -shared -Wl,-soname,libsogou_m3.so -Wl,--build-id=sha1 \
	  -Wl,-rpath,$(RPATH_DIR) $(TARGET_LDFLAGS) $(EXTRA_LDFLAGS) \
	  $(LIBM3_OBJ) $(LV_OBJ) -lm -pthread -o $@

$(SHELL_BIN): $(SYSUI_OBJ) $(LIBM3_SO)
	@mkdir -p $(dir $@)
	$(CC) $(SYSUI_OBJ) -L$(dir $(LIBM3_SO)) -lsogou_m3 \
	  -Wl,--export-dynamic -Wl,--gc-sections -Wl,--build-id=sha1 -Wl,-rpath,$(RPATH_DIR) $(TARGET_LDFLAGS) $(EXTRA_LDFLAGS) \
	  -lz -ldl -lm -pthread -o $@

define APP_RULES
APP_SRC_$(1) := $$(wildcard apps/$(1)/*.c)
APP_OBJ_$(1) := $$(patsubst apps/$(1)/%.c,$(BUILD_DIR)/apps/$(1)/%.o,$$(APP_SRC_$(1)))

$(BUILD_DIR)/apps/$(1)/%.o: apps/$(1)/%.c include/sogou_app_sdk.h lv_conf.h Makefile
	@mkdir -p $$(dir $$@)
	$$(CC) $$(CPPFLAGS) $$(CFLAGS_STRICT) -MMD -MP -c $$< -o $$@

$(APPS_OUT)/$(1)/app.so: $$(APP_OBJ_$(1)) $(LIBM3_SO)
	@mkdir -p $$(dir $$@)
	$$(CC) -shared -Wl,--gc-sections -Wl,--build-id=sha1 -Wl,-rpath,$(RPATH_DIR) \
	  $$(APP_OBJ_$(1)) -L$$(dir $(LIBM3_SO)) -lsogou_m3 $$(TARGET_LDFLAGS) $$(EXTRA_LDFLAGS) -lm -o $$@

$(APPS_OUT)/$(1)/manifest.json: apps/$(1)/manifest.json
	@mkdir -p $$(dir $$@)
	cp -f $$< $$@
endef

$(foreach a,$(APPS),$(eval $(call APP_RULES,$(a))))

$(BUILD_DIR)/libm3/%.o: libm3/%.c include/sogou_app_sdk.h lv_conf.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS_STRICT) -MMD -MP -c $< -o $@

$(BUILD_DIR)/systemui/%.o: systemui/%.c include/sogou_app_sdk.h lv_conf.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS_STRICT) -MMD -MP -c $< -o $@

$(BUILD_DIR)/lvgl/%.o: $(LVGL_DIR)/src/%.c lv_conf.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS_LVGL) -MMD -MP -c $< -o $@

clean:
	rm -rf -- "$(BUILD_DIR)"

-include $(shell find $(BUILD_DIR) -name '*.d' 2>/dev/null)
