# pi-ezlink: wireless serial bridge for RP2350 boards with a CYW43439 wireless chip.
#
#   make setup     once: fetch the core and compiler (about 2 GB)
#   make           build $(BUILD)/pi-ezlink-$(BOARD).uf2; BOARD=... picks the board
#   make upload    copy it to the board while it is in BOOT mode
#
# Needs git, python3, patch and GNU make. The recipes follow the core's platform.txt and
# the board's entry in boards.txt (ARM, 150 MHz, IPv4 + Bluetooth, no filesystem).
CORE     ?= $(HOME)/arduino-pico
CORE_TAG := 6.5.0
BOARD    ?= rp2350b-plus-w
BUILD    ?= /tmp/pi-ezlink/$(BOARD)

# ---- boards ------------------------------------------------------------------
# From the core's boards.txt: build.variant, build.board, build.usbpid, the flash
# size in MB, and PICO_CYW43_PINOUT if build.extra_flags has it (the default is the
# Pico 2 W's wiring). To move the target's pins, add e.g. -DPIN_TARGET_TX=8; see
# config.h.
ifeq ($(BOARD),rp2350b-plus-w)        # Waveshare RP2350B-Plus-W
VARIANT     := waveshare_rp2350b_plus_w
BOARD_ID    := WAVESHARE_RP2350B_PLUS_W
USB_PID     := 0xf00a
FLASH_MB    := 16
BOARD_FLAGS := -DPICO_CYW43_PINOUT=36,37,37,37,39,38
else ifeq ($(BOARD),pico2w)           # Raspberry Pi Pico 2 W
VARIANT     := rpipico2w
BOARD_ID    := RASPBERRY_PI_PICO_2W
USB_PID     := 0xf00f
FLASH_MB    := 4
BOARD_FLAGS :=
else
$(error Unknown BOARD '$(BOARD)': use rp2350b-plus-w or pico2w)
endif

# The last four flash sectors hold the Bluetooth pairings (two), the settings, and a
# block that picotool adds. Updates leave the first three alone.
FLASH_SIZE   := $(shell expr $(FLASH_MB) \* 1048576)
FLASH_LENGTH := $(shell expr $(FLASH_SIZE) - 16384)
PAIRINGS     := $(shell expr 268435456 + $(FLASH_LENGTH))
EEPROM_START := $(shell expr $(PAIRINGS) + 8192)

TOOL := $(CORE)/system/arm-none-eabi/bin/arm-none-eabi-
CC   := $(TOOL)gcc
CXX  := $(TOOL)g++
PY   := python3 -I
LIB  := $(CORE)/lib/rp2350
BTSTACK_RFCOMM := $(CORE)/pico-sdk/lib/btstack/src/classic/rfcomm.c

SRC      := $(wildcard *.cpp)
LIBS     := WiFi lwIP_CYW43 lwIP_Ethernet WebServer http-parser Hash MD5Builder EEPROM SimpleMDNS LittleFS SPI Updater PicoOTA
LIB_DIRS := $(foreach l,$(LIBS),$(firstword $(wildcard $(CORE)/libraries/$(l)/src $(CORE)/libraries/$(l))))
CORE_SRC := $(shell find $(CORE)/cores/rp2040 $(LIB_DIRS) -not -path '*/examples/*' -not -name SerialUSB.cpp \
              \( -name '*.c' -o -name '*.cpp' -o -name '*.S' \) 2>/dev/null)

OBJ      := $(SRC:%=$(BUILD)/%.o) $(BUILD)/rfcomm.c.o $(BUILD)/cdc_device.c.o
CORE_OBJ := $(patsubst $(CORE)/%,$(BUILD)/core/%.o,$(CORE_SRC))

ARCH := -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp -mcmse
DEFS := -DF_CPU=150000000L -DARDUINO=10819 -DARDUINO_ARCH_RP2040 \
  -DARDUINO_$(BOARD_ID) -DBOARD_NAME='"$(BOARD_ID)"' -DARDUINO_VARIANT='"$(VARIANT)"' \
  -DPICO_CYW43_SUPPORTED=1 -DCYW43_PIN_WL_DYNAMIC=1 $(BOARD_FLAGS) \
  -DWIFICC=CYW43_COUNTRY_WORLDWIDE \
  -DPICO_FLASH_SIZE_BYTES=$(FLASH_SIZE) -DFS_START=$(EEPROM_START) -DFS_END=$(EEPROM_START) \
  -DLWIP_IPV6=0 -DLWIP_IPV4=1 -DENABLE_CLASSIC=1 -DENABLE_BLE=1 -DCYW43_ENABLE_BLUETOOTH=1 \
  -DLWIP_IGMP=1 -DLWIP_CHECKSUM_CTRL_PER_NETIF=1 \
  -DFILE_COPY_CONSTRUCTOR_SELECT=FILE_COPY_CONSTRUCTOR_PUBLIC -DUSE_UTF8_LONG_NAMES=1 \
  -DDISABLE_FS_H_WARNING=1 \
  -DUSBD_PID=$(USB_PID) -DUSBD_VID=0x2e8a -DUSBD_MAX_POWER_MA=500 \
  -DUSB_MANUFACTURER='"pi-ezlink"' -DUSB_PRODUCT='"pi-ezlink"' \
  @$(CORE)/lib/platform_def.txt @$(LIB)/platform_def.txt
INC  := -I$(BUILD)/usb -iprefix$(CORE)/ @$(LIB)/platform_inc.txt @$(CORE)/lib/core_inc.txt -I$(CORE)/include \
  -I$(CORE)/cores/rp2040 -I$(CORE)/variants/$(VARIANT) -I$(BUILD) \
  $(LIB_DIRS:%=-I%)
FLAGS    := $(ARCH) $(DEFS) $(INC) -ffunction-sections -fdata-sections -fno-exceptions \
  -Werror=return-type -Wno-psabi -MMD -g -pipe -Os
CFLAGS   := $(FLAGS) -std=gnu23
CXXFLAGS := $(FLAGS) -std=gnu++23 -fno-rtti -Wno-volatile
OUT      := $(BUILD)/pi-ezlink-$(BOARD)

all: $(OUT).uf2

setup:
	test -d $(CORE) || git clone --depth 1 -b $(CORE_TAG) https://github.com/earlephilhower/arduino-pico $(CORE)
	cd $(CORE) && git submodule update --init --depth 1 ArduinoCore-API pico-sdk lib/tlsf \
	  libraries/LittleFS/lib/littlefs libraries/http-parser/lib/http-parser
	cd $(CORE)/pico-sdk && git submodule update --init --depth 1
	cd $(CORE)/tools && python3 get.py

$(OUT).uf2: $(OUT).elf
	$(CORE)/system/picotool/picotool uf2 convert $< $@ --family rp2350-arm-s --abs-block

$(OUT).elf: $(OBJ) $(BUILD)/core.a $(BUILD)/boot2.o $(BUILD)/memmap.ld
	@echo linking; $(CXX) $(ARCH) $(DEFS) -Os -u _printf_float -u _scanf_float -L$(BUILD) \
	  @$(LIB)/platform_wrap.txt @$(CORE)/lib/core_wrap.txt \
	  @$(CORE)/libraries/LittleFS/src/wrap_lfs_wraps.inc \
	  -Wl,--check-sections -Wl,--gc-sections -Wl,--unresolved-symbols=report-all \
	  -Wl,--warn-common @$(CORE)/lib/platform_undefined.txt \
	  -Wl,--script=$(BUILD)/memmap.ld -Wl,-Map,$(OUT).map -Wl,--no-warn-rwx-segments -o $@ \
	  -Wl,--start-group $(OBJ) $(BUILD)/core.a $(BUILD)/boot2.o $(LIB)/ota.o \
	  $(LIB)/libpico.a $(LIB)/liblwip-bt.a $(LIB)/libbearssl.a -lm -lc -lstdc++ -lc -Wl,--end-group
	$(TOOL)size $@

# The core puts the pairings in the middle of the program, where each update erases them.
$(BUILD)/memmap.ld: Makefile
	$(PY) $(CORE)/tools/simplesub.py --input $(LIB)/memmap_default.ld --out $@ \
	  --sub __FLASH_LENGTH__ $(FLASH_LENGTH) --sub __EEPROM_START__ $(EEPROM_START) \
	  --sub __FS_START__ $(EEPROM_START) --sub __FS_END__ $(EEPROM_START) \
	  --sub __RAM_LENGTH__ 512k --sub __PSRAM_LENGTH__ 0x000000
	sed -i.orig 's/^    \.rodata : {/    .pairings $(PAIRINGS) (NOLOAD) : { KEEP(*(.rodata*__bluetooth_tlv)) }\n&/' $@
	@grep -q '^    \.pairings' $@ || { rm $@; echo "memmap_default.ld changed: update the edit above"; exit 1; }

$(BUILD)/boot2.o:
	@mkdir -p $(@D)
	@echo $(@F); $(CC) $(ARCH) $(DEFS) -c $(CORE)/boot2/rp2350/none.S \
	  -I$(CORE)/pico-sdk/src/rp2350/hardware_regs/include \
	  -I$(CORE)/pico-sdk/src/common/pico_binary_info/include -o $@

# BTstack's rfcomm.c with rfcomm.patch applied. The object replaces the one in
# liblwip-bt.a at link time.
$(BUILD)/rfcomm.c: $(BTSTACK_RFCOMM) rfcomm.patch
	@mkdir -p $(@D)
	patch -s -o $@ $< rfcomm.patch || { rm -f $@; exit 1; }
$(BUILD)/rfcomm.c.o: $(BUILD)/rfcomm.c
	@echo $(@F); $(CC) $(CFLAGS) -DNDEBUG -c $< -o $@

# TinyUSB's serial driver for two ports, where the core has one. It also replaces an
# object in the core's library.
$(BUILD)/usb/tusb_config.h: $(CORE)/include/tusb_config.h Makefile
	@mkdir -p $(@D)
	sed -e 's/CFG_TUD_CDC  .*/CFG_TUD_CDC (2)/' -e 's/\(CFG_TUD_CDC_.X_BUFSIZE\).*/\1 (2048)/' $< >$@
	@test "$$(grep -cE 'CFG_TUD_CDC \(2\)|CFG_TUD_CDC_[RT]X_BUFSIZE \(2048\)' $@)" = 3 || \
	  { rm $@; echo "tusb_config.h changed: update the edits above"; exit 1; }
$(BUILD)/cdc_device.c.o: $(CORE)/pico-sdk/lib/tinyusb/src/class/cdc/cdc_device.c
	@echo $(@F); $(CC) $(CFLAGS) -c $< -o $@
$(OBJ): $(BUILD)/usb/tusb_config.h
$(CORE_OBJ): | $(BUILD)/usb/tusb_config.h

$(BUILD)/core.a: $(CORE_OBJ)
	@rm -f $@
	@$(TOOL)ar rcs $@ $^

$(BUILD)/Updater_Signing.h:
	@mkdir -p $(@D)
	echo '#define ARDUINO_SIGNING 0' >$@
$(CORE_OBJ): | $(BUILD)/Updater_Signing.h

$(BUILD)/core/%.c.o: $(CORE)/%.c
	@mkdir -p $(@D)
	@echo $(@F); $(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/core/%.cpp.o: $(CORE)/%.cpp
	@mkdir -p $(@D)
	@echo $(@F); $(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/core/%.S.o: $(CORE)/%.S
	@mkdir -p $(@D)
	@echo $(@F); $(CC) $(FLAGS) -x assembler-with-cpp -c $< -o $@
$(BUILD)/%.cpp.o: %.cpp Makefile
	@mkdir -p $(@D)
	@echo $(@F); $(CXX) $(CXXFLAGS) -Wall -Wextra -Wno-format -c $< -o $@

# PC tests: the command matcher, the Bluetooth code against BTstack's rfcomm.c, and
# the USB code against TinyUSB's cdc_device.c
BTS   := $(CORE)/pico-sdk/lib/btstack
T     := $(BUILD)/test
TINC  := -Itest/host -I. -I$(BTS)/src -I$(BTS)/src/ble -I$(BTS)/src/classic \
  $(foreach d,bluedroid/encoder/include bluedroid/decoder/include yxml rijndael micro-ecc,-I$(BTS)/3rd-party/$(d))
TUSB  := $(CORE)/pico-sdk/lib/tinyusb/src
SAN   := -g -fsanitize=address,undefined
test: $(BUILD)/rfcomm.c
	@mkdir -p $(T)
	g++ -std=c++17 -Wall -Wextra $(SAN) -I. test/atcmd_test.cpp atcmd.cpp -o $(T)/atcmd && $(T)/atcmd
	for f in $(BUILD)/rfcomm.c $(BTS)/src/btstack_memory.c $(BTS)/src/btstack_memory_pool.c \
	  $(BTS)/src/btstack_linked_list.c $(BTS)/src/btstack_util.c; do \
	  gcc -w $(SAN) $(TINC) -c $$f -o $(T)/$$(basename $$f).o || exit 1; done
	g++ -std=c++17 -fpermissive -w $(SAN) $(TINC) test/spp_test.cpp \
	  spp.cpp session.cpp atcmd.cpp $(T)/*.o -o $(T)/spp && $(T)/spp
	mkdir -p $(T)/usb
	for f in class/cdc/cdc_device.c common/tusb_fifo.c; do \
	  gcc -w $(SAN) -Itest/host -I$(TUSB) -c $(TUSB)/$$f -o $(T)/usb/$$(basename $$f).o || exit 1; done
	g++ -std=c++17 -fpermissive -w $(SAN) -Itest/host -I. -I$(TUSB) test/usb_test.cpp \
	  usb_target.cpp session.cpp $(T)/usb/*.o -o $(T)/usb_test && $(T)/usb_test

upload: $(OUT).uf2
	$(CORE)/system/picotool/picotool load $< -f -x

clean:
	rm -rf $(BUILD)

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
.PHONY: all setup test upload clean
