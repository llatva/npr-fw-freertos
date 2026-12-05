######################################
# NPR-70 FreeRTOS Makefile
######################################

.DEFAULT_GOAL := help

TARGET = NPR70_FreeRTOS
DEBUG = 1
OPT = -Og
BUILD_DIR = build
APP_BASE_ADDR ?= 0x08002000
APP_REGION_SIZE_BYTES := 251904
BOOTLOADER_BIN ?= bootloader/bootloader.bin

C_SOURCES = Core/Src/main.c
C_SOURCES += Core/Src/system_stm32l4xx.c
C_SOURCES += Core/Src/syscalls.c
C_SOURCES += Core/Src/stm32l4xx_hal_msp.c
C_SOURCES += Core/Src/stm32l4xx_it.c
C_SOURCES += Core/Src/stm32l4xx_hal_timebase_tim.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_cortex.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_rcc.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_rcc_ex.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_flash.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_flash_ex.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_flash_ramfunc.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_gpio.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_dma.c
# C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_dma_ex.c  # Not in mbed HAL version
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_pwr.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_pwr_ex.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_tim.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_tim_ex.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_uart.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_uart_ex.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_spi.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_spi_ex.c
C_SOURCES += Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal_iwdg.c
C_SOURCES += Middleware/FreeRTOS/tasks.c
C_SOURCES += Middleware/FreeRTOS/queue.c
C_SOURCES += Middleware/FreeRTOS/list.c
C_SOURCES += Middleware/FreeRTOS/timers.c
C_SOURCES += Middleware/FreeRTOS/event_groups.c
C_SOURCES += Middleware/FreeRTOS/stream_buffer.c
C_SOURCES += Middleware/FreeRTOS/portable/GCC/ARM_CM4F/port.c
C_SOURCES += Middleware/FreeRTOS/portable/MemMang/heap_4.c

# Application sources
C_SOURCES += Application/Ethernet/w5500_driver.c
C_SOURCES += Application/Radio/si4463_driver.c
C_SOURCES += Application/Memory/ext_sram_driver.c
C_SOURCES += Application/Memory/config_flash.c
C_SOURCES += Application/Common/app_common.c
C_SOURCES += Application/Common/fec_codec.c
C_SOURCES += Application/Common/watchdog.c

# Task sources (combined implementations only)
C_SOURCES += Application/Tasks/task_radio_combined.c
C_SOURCES += Application/Tasks/task_tdma.c
C_SOURCES += Application/Tasks/task_signaling.c
C_SOURCES += Application/Tasks/task_dhcp_arp.c
C_SOURCES += Application/Tasks/task_snmp.c
C_SOURCES += Application/Tasks/task_telnet.c
C_SOURCES += Application/Tasks/task_serial_cli.c
C_SOURCES += Application/Tasks/task_ethernet.c
C_SOURCES += Application/Tasks/task_monitor.c

# Common/shared modules
C_SOURCES += Application/Common/cli_commands.c

ASM_SOURCES = Core/Src/startup_stm32l432xx.s

PREFIX = arm-none-eabi-
CC = $(PREFIX)gcc
AS = $(PREFIX)gcc -x assembler-with-cpp
CP = $(PREFIX)objcopy
SZ = $(PREFIX)size
DFU_UTIL = dfu-util
ST_FLASH = st-flash
ST_FLASH_FLAGS ?= --connect-under-reset --reset
HEX = $(CP) -O ihex
BIN = $(CP) -O binary -S

CPU = -mcpu=cortex-m4
FPU = -mfpu=fpv4-sp-d16
FLOAT-ABI = -mfloat-abi=hard
MCU = $(CPU) -mthumb $(FPU) $(FLOAT-ABI)

C_DEFS = -DUSE_HAL_DRIVER -DSTM32L432xx -DARM_MATH_CM4
C_DEFS += -DUSER_VECT_TAB_ADDRESS -DVECT_TAB_OFFSET=0x00002000U

C_INCLUDES = -ICore/Inc
C_INCLUDES += -IApplication/Common
C_INCLUDES += -IApplication/Tasks
C_INCLUDES += -IApplication/Ethernet
C_INCLUDES += -IApplication/Radio
C_INCLUDES += -IApplication/Memory
C_INCLUDES += -IDrivers/STM32L4xx_HAL_Driver/Inc
C_INCLUDES += -IDrivers/STM32L4xx_HAL_Driver/Inc/Legacy
C_INCLUDES += -IDrivers/CMSIS/Device/ST/STM32L4xx/Include
C_INCLUDES += -IDrivers/CMSIS/Include
C_INCLUDES += -IMiddleware/FreeRTOS/include
C_INCLUDES += -IMiddleware/FreeRTOS/portable/GCC/ARM_CM4F

ASFLAGS = $(MCU) $(OPT) -Wall -fdata-sections -ffunction-sections
CFLAGS = $(MCU) $(C_DEFS) $(C_INCLUDES) $(OPT) -Wall -fdata-sections -ffunction-sections

ifeq ($(DEBUG), 1)
CFLAGS += -g -gdwarf-2
endif

CFLAGS += -MMD -MP -MF"$(@:%.o=%.d)"

LDSCRIPT = STM32L432KC.ld
LIBS = -lc -lm -lnosys
LDFLAGS = $(MCU) -specs=nano.specs -T$(LDSCRIPT) $(LIBS) -Wl,-Map=$(BUILD_DIR)/$(TARGET).map,--cref -Wl,--gc-sections

all: build

.PHONY: help build clean rebuild report flash flash-app-stlink flash-bootloader dfu-flash bootloader

help:
	@printf "Usage:\n"
	@printf "  make               Show this help\n"
	@printf "  make build         Build app ELF/HEX/BIN and print memory report\n"
	@printf "  make rebuild       Clean then build app\n"
	@printf "  make bootloader    Build standalone DFU handoff bootloader\n"
	@printf "  make flash-bootloader  Flash bootloader at 0x08000000 (st-flash)\n"
	@printf "  make flash-app-stlink  Flash app BIN at $(APP_BASE_ADDR) (st-flash)\n"
	@printf "  make dfu-flash     Flash app BIN with dfu-util to $(APP_BASE_ADDR)\n"
	@printf "  make flash         Alias of flash-app-stlink\n"
	@printf "  make clean         Remove build artifacts\n"

OBJECTS = $(addprefix $(BUILD_DIR)/,$(notdir $(C_SOURCES:.c=.o)))
vpath %.c $(sort $(dir $(C_SOURCES)))
OBJECTS += $(addprefix $(BUILD_DIR)/,$(notdir $(ASM_SOURCES:.s=.o)))
vpath %.s $(sort $(dir $(ASM_SOURCES)))

$(BUILD_DIR)/%.o: %.c Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) -c $(CFLAGS) -Wa,-a,-ad,-alms=$(BUILD_DIR)/$(notdir $(<:.c=.lst)) $< -o $@

$(BUILD_DIR)/%.o: %.s Makefile
	@mkdir -p $(BUILD_DIR)
	$(AS) -c $(CFLAGS) $< -o $@

$(BUILD_DIR)/$(TARGET).elf: $(OBJECTS) Makefile
	$(CC) $(OBJECTS) $(LDFLAGS) -o $@
	@echo ""
	@echo "=== Firmware Build Complete ==="
	@$(SZ) $@
	@echo ""
	@echo "=== Memory Usage ==="
	@size_output=$$($(SZ) $@ | tail -1); \
	text=$$(echo $$size_output | awk '{print $$1}'); \
	data=$$(echo $$size_output | awk '{print $$2}'); \
	bss=$$(echo $$size_output | awk '{print $$3}'); \
	flash_used=$$((text + data)); \
	flash_total=262144; \
	ram_used=$$((data + bss)); \
	ram_total=65536; \
	flash_pct=$$((flash_used * 100 / flash_total)); \
	ram_pct=$$((ram_used * 100 / ram_total)); \
	flash_free=$$((flash_total - flash_used)); \
	ram_free=$$((ram_total - ram_used)); \
	flash_free_pct=$$((100 - flash_pct)); \
	ram_free_pct=$$((100 - ram_pct)); \
	echo "Flash: $$flash_used / $$flash_total bytes ($$flash_pct% used, $$flash_free_pct% FREE) - $$flash_free bytes available"; \
	echo "RAM:   $$ram_used / $$ram_total bytes ($$ram_pct% used, $$ram_free_pct% FREE) - $$ram_free bytes available"; \
	echo ""

report: $(BUILD_DIR)/$(TARGET).elf
	@used=$$($(SZ) -B $< | tail -1 | awk '{print $$1 + $$2}'); \
	app_pct=$$(awk -v used="$$used" -v cap="$(APP_REGION_SIZE_BYTES)" 'BEGIN { printf "%.2f", (used / cap) * 100 }'); \
	printf "App flash usage: %d / %d bytes\n" "$$used" "$(APP_REGION_SIZE_BYTES)"; \
	printf "  App-region usage: %s%%\n" "$$app_pct"; \
	if [ "$$used" -gt "$(APP_REGION_SIZE_BYTES)" ]; then \
		printf "Warning: image exceeds application region size (%d bytes).\n" "$(APP_REGION_SIZE_BYTES)"; \
	fi

$(BUILD_DIR)/%.hex: $(BUILD_DIR)/%.elf
	@mkdir -p $(BUILD_DIR)
	$(HEX) $< $@

$(BUILD_DIR)/%.bin: $(BUILD_DIR)/%.elf
	@mkdir -p $(BUILD_DIR)
	$(BIN) $< $@

clean:
	-rm -fR $(BUILD_DIR)
	-$(MAKE) -C bootloader clean

build: $(BUILD_DIR)/$(TARGET).elf $(BUILD_DIR)/$(TARGET).hex $(BUILD_DIR)/$(TARGET).bin report

rebuild: clean build

bootloader:
	$(MAKE) -C bootloader

flash-app-stlink: build
	$(ST_FLASH) $(ST_FLASH_FLAGS) write $(BUILD_DIR)/$(TARGET).bin $(APP_BASE_ADDR)

flash: flash-app-stlink

flash-bootloader: bootloader
	@if [ ! -f "$(BOOTLOADER_BIN)" ]; then \
		echo "Bootloader image not found at $(BOOTLOADER_BIN)"; \
		exit 1; \
	fi
	$(ST_FLASH) $(ST_FLASH_FLAGS) write $(BOOTLOADER_BIN) 0x08000000

dfu-flash: $(BUILD_DIR)/$(TARGET).bin
	$(DFU_UTIL) -d 0483:df11 -a 0 -s $(APP_BASE_ADDR):leave -D $(BUILD_DIR)/$(TARGET).bin

-include $(wildcard $(BUILD_DIR)/*.d)

