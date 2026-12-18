# CH32V307 v3.17: USBHS composite MSC+CDC single cable - clang/lld locally, GCC auto-detect for CI
TARGET := ch32v307-msc-v317
BUILD  := build
SRCS := src/main.c src/msc.c src/usbhs_device.c src/usbhs_desc.c \
        vendor/src/system_ch32v30x.c vendor/src/ch32v30x_rcc.c \
        vendor/src/ch32v30x_gpio.c vendor/src/ch32v30x_misc.c
OBJS := $(SRCS:%.c=$(BUILD)/%.o) $(BUILD)/src/startup.o
INCS := -Isrc -Ivendor/inc
ARCH := -march=rv32imac -mabi=ilp32
CFLAGS := $(ARCH) -Os -Wall -Wextra -ffreestanding -fno-builtin -DMSC_TRANSPORT_HS \
          -ffunction-sections -fdata-sections $(INCS)

ifneq ($(shell command -v riscv-none-elf-gcc 2>/dev/null),)
  CROSS := riscv-none-elf-
  CC := $(CROSS)gcc
  LD := $(CROSS)gcc
  LDFLAGS := $(ARCH) -nostdlib -T Link.ld -Wl,--gc-sections
  OBJCOPY := $(CROSS)objcopy
  SIZE := $(CROSS)size
else ifneq ($(shell command -v riscv64-unknown-elf-gcc 2>/dev/null),)
  CROSS := riscv64-unknown-elf-
  CC := $(CROSS)gcc
  LD := $(CROSS)gcc
  LDFLAGS := $(ARCH) -nostdlib -T Link.ld -Wl,--gc-sections
  OBJCOPY := $(CROSS)objcopy
  SIZE := $(CROSS)size
else
  CC := clang --target=riscv32
  LD := ld.lld-23
  LDFLAGS := -T Link.ld --gc-sections
  OBJCOPY := llvm-objcopy-23
  SIZE := llvm-size-23
endif

all: $(BUILD)/$(TARGET).bin $(BUILD)/$(TARGET).hex
	$(SIZE) $(BUILD)/$(TARGET).elf

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/src/startup.o: src/startup_ch32v30x_D8C.S
	@mkdir -p $(dir $@)
	$(CC) $(ARCH) -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OBJS) Link.ld
	$(LD) $(LDFLAGS) $(OBJS) -o $@

$(BUILD)/%.bin: $(BUILD)/%.elf
	$(OBJCOPY) -R .stack -R .bss -O binary $< $@

$(BUILD)/%.hex: $(BUILD)/%.elf
	$(OBJCOPY) -R .stack -R .bss -O ihex $< $@

clean:
	rm -rf $(BUILD)
.PHONY: all clean
