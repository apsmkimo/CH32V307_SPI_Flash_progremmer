# Auto-detect toolchain: CI installs xPack riscv-none-elf-gcc,
# apt provides riscv64-unknown-elf-gcc. Explicit CROSS_COMPILE= wins.
ifeq ($(origin CROSS_COMPILE),undefined)
CROSS_COMPILE := $(shell command -v riscv-none-elf-gcc >/dev/null 2>&1 && echo riscv-none-elf- || echo riscv64-unknown-elf-)
endif
CC      := $(CROSS_COMPILE)gcc
OBJCOPY := $(CROSS_COMPILE)objcopy
SIZE    := $(CROSS_COMPILE)size

TARGET  := ch32v307-spi-flash-programmer
BUILD   := build
CFLAGS  := -march=rv32imac -mabi=ilp32 -Os -Wall -Wextra -ffreestanding -nostdlib -Isrc
LDFLAGS := -march=rv32imac -mabi=ilp32 -nostdlib -T ch32v307.ld

OBJS := $(BUILD)/startup.o $(BUILD)/main.o

all: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).bin $(BUILD)/$(TARGET).hex
	$(SIZE) $(BUILD)/$(TARGET).elf

$(BUILD)/%.o: src/%.c src/board.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: src/%.S
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OBJS) ch32v307.ld
	$(CC) $(LDFLAGS) $(OBJS) -o $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/$(TARGET).hex: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O ihex $< $@

clean:
	rm -rf $(BUILD)
.PHONY: all clean
