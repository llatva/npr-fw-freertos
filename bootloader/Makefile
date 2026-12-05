CC := arm-none-eabi-gcc
OBJCOPY := arm-none-eabi-objcopy
SIZE := arm-none-eabi-size

CPPFLAGS := \
	-I../Drivers/CMSIS/Include \
	-I../Drivers/CMSIS/Device/ST/STM32L4xx/Include

CFLAGS := -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard \
	-O2 -g -ffreestanding -fdata-sections -ffunction-sections -Wall -Wextra -Werror \
	-DSTM32L432xx
LDFLAGS := -nostdlib -Wl,--gc-sections -Wl,--entry=Reset_Handler -T bootloader.ld

ELF := bootloader.elf
BIN := bootloader.bin
HEX := bootloader.hex

.PHONY: all clean

all: $(BIN)

$(ELF): dfu_bootloader.c bootloader.ld
	$(CC) $(CPPFLAGS) $(CFLAGS) -c dfu_bootloader.c -o dfu_bootloader.o
	$(CC) $(CPPFLAGS) $(CFLAGS) dfu_bootloader.o $(LDFLAGS) -o $(ELF)
	$(OBJCOPY) -O binary $(ELF) $(BIN)
	$(OBJCOPY) -O ihex $(ELF) $(HEX)
	$(SIZE) $(ELF)

$(BIN): $(ELF)

clean:
	rm -f *.o $(ELF) $(BIN) $(HEX)
