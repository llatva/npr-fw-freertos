#!/bin/bash
###############################################################################
# NPR-70 FreeRTOS Port - Dependency Download Script
# Downloads FreeRTOS kernel, STM32 HAL drivers, and CMSIS
###############################################################################

set -e  # Exit on error

echo "======================================================================"
echo "NPR-70 FreeRTOS Port - Downloading Dependencies"
echo "======================================================================"
echo ""

# Color codes for output
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
RED='\033[0;31m'
NC='\033[0m' # No Color

# Get script directory
SCRIPT_DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
cd "$SCRIPT_DIR"

###############################################################################
# Download FreeRTOS Kernel LTS 11.3.0
###############################################################################

echo -e "${YELLOW}[1/3] Downloading FreeRTOS Kernel LTS...${NC}"

if [ -f "Middleware/FreeRTOS/tasks.c" ]; then
    echo -e "${YELLOW}FreeRTOS already exists. Skipping download.${NC}"
else
    # Clean up empty dir just in case
    rm -rf Middleware/FreeRTOS
    mkdir -p Middleware
    cd Middleware
    
    echo "Cloning FreeRTOS kernel repository..."
    git clone --branch V11.3.0 --depth 1 \
        https://github.com/FreeRTOS/FreeRTOS-Kernel.git FreeRTOS
    
    cd FreeRTOS
    
    # Remove unnecessary files to save space
    echo "Cleaning up unnecessary files..."
    rm -rf .github
    rm -rf Demo
    rm -rf docs
    rm -f .gitignore
    rm -rf .git
    
    cd ../..
    
    echo -e "${GREEN}✓ FreeRTOS kernel downloaded successfully${NC}"
fi

echo ""

###############################################################################
# Download STM32L4 HAL Drivers
###############################################################################

echo -e "${YELLOW}[2/3] Downloading STM32L4 HAL Drivers...${NC}"

if [ -f "Drivers/STM32L4xx_HAL_Driver/Inc/stm32l4xx_hal.h" ]; then
    echo -e "${YELLOW}STM32 HAL already exists. Skipping download.${NC}"
else
    # Clean up
    rm -rf Drivers/STM32L4xx_HAL_Driver
    mkdir -p Drivers
    cd Drivers
    
    echo "Cloning STM32L4xx HAL Driver repository..."
    git clone --depth 1 \
        https://github.com/STMicroelectronics/stm32l4xx_hal_driver.git STM32L4xx_HAL_Driver
    
    cd STM32L4xx_HAL_Driver
    rm -rf .git .github
    cd ../..
    
    echo -e "${GREEN}✓ STM32 HAL drivers downloaded successfully${NC}"
fi

echo ""

###############################################################################
# Download CMSIS
###############################################################################

echo -e "${YELLOW}[3/3] Downloading CMSIS Headers...${NC}"

if [ -f "Drivers/CMSIS/Include/core_cm4.h" ] && [ -f "Drivers/CMSIS/Device/ST/STM32L4xx/Include/stm32l432xx.h" ]; then
    echo -e "${YELLOW}CMSIS headers already exist. Skipping download.${NC}"
else
    mkdir -p Drivers/CMSIS/Include
    mkdir -p Drivers/CMSIS/Device/ST/STM32L4xx/Include
    
    echo "Cloning CMSIS Core repository..."
    git clone --depth 1 https://github.com/STMicroelectronics/cmsis_core.git temp_cmsis_core
    echo "Copying CMSIS Core headers..."
    cp -r temp_cmsis_core/CMSIS/Core/Include/* Drivers/CMSIS/Include/
    
    echo "Cloning CMSIS Device L4 repository..."
    git clone --depth 1 https://github.com/STMicroelectronics/cmsis_device_l4.git temp_cmsis_device
    echo "Copying CMSIS Device L4 headers..."
    cp -r temp_cmsis_device/Include/* Drivers/CMSIS/Device/ST/STM32L4xx/Include/
    
    echo "Cleaning up temporary CMSIS files..."
    rm -rf temp_cmsis_core temp_cmsis_device
    
    echo -e "${GREEN}✓ CMSIS headers downloaded successfully${NC}"
fi

echo ""

###############################################################################
# Verify downloaded files
###############################################################################

echo -e "${YELLOW}Verifying downloaded files...${NC}"
echo ""

ERRORS=0

# Check FreeRTOS (FreeRTOS-Kernel repo has files at root, not in Source/)
if [ -f "Middleware/FreeRTOS/tasks.c" ]; then
    echo -e "${GREEN}✓${NC} FreeRTOS kernel: tasks.c found"
else
    echo -e "${RED}✗${NC} FreeRTOS kernel: tasks.c NOT FOUND"
    ERRORS=$((ERRORS + 1))
fi

if [ -f "Middleware/FreeRTOS/queue.c" ]; then
    echo -e "${GREEN}✓${NC} FreeRTOS kernel: queue.c found"
else
    echo -e "${RED}✗${NC} FreeRTOS kernel: queue.c NOT FOUND"
    ERRORS=$((ERRORS + 1))
fi

if [ -d "Middleware/FreeRTOS/portable/GCC/ARM_CM4F" ]; then
    echo -e "${GREEN}✓${NC} FreeRTOS port: ARM_CM4F found"
else
    echo -e "${RED}✗${NC} FreeRTOS port: ARM_CM4F NOT FOUND"
    ERRORS=$((ERRORS + 1))
fi

if [ -f "Middleware/FreeRTOS/portable/MemMang/heap_4.c" ]; then
    echo -e "${GREEN}✓${NC} FreeRTOS heap: heap_4.c found"
else
    echo -e "${RED}✗${NC} FreeRTOS heap: heap_4.c NOT FOUND"
    ERRORS=$((ERRORS + 1))
fi

# Check STM32 HAL
if [ -f "Drivers/STM32L4xx_HAL_Driver/Inc/stm32l4xx_hal.h" ]; then
    echo -e "${GREEN}✓${NC} STM32 HAL: Header file found"
else
    echo -e "${RED}✗${NC} STM32 HAL: Header file NOT FOUND"
    ERRORS=$((ERRORS + 1))
fi

if [ -f "Drivers/STM32L4xx_HAL_Driver/Src/stm32l4xx_hal.c" ]; then
    echo -e "${GREEN}✓${NC} STM32 HAL: Source file found"
else
    echo -e "${RED}✗${NC} STM32 HAL: Source file NOT FOUND"
    ERRORS=$((ERRORS + 1))
fi

if [ -f "Drivers/CMSIS/Include/core_cm4.h" ]; then
    echo -e "${GREEN}✓${NC} CMSIS: Cortex-M4 core headers found"
else
    echo -e "${RED}✗${NC} CMSIS: Cortex-M4 core headers NOT FOUND"
    ERRORS=$((ERRORS + 1))
fi

if [ -f "Drivers/CMSIS/Device/ST/STM32L4xx/Include/stm32l432xx.h" ]; then
    echo -e "${GREEN}✓${NC} CMSIS: STM32L432 device headers found"
else
    echo -e "${RED}✗${NC} CMSIS: STM32L432 device headers NOT FOUND"
    ERRORS=$((ERRORS + 1))
fi

echo ""

###############################################################################
# Summary
###############################################################################

if [ $ERRORS -eq 0 ]; then
    echo -e "${GREEN}======================================================================"
    echo -e "SUCCESS: All dependencies downloaded and verified!"
    echo -e "======================================================================${NC}"
    echo ""
    echo "Directory structure:"
    echo "  Middleware/FreeRTOS/       - FreeRTOS kernel"
    echo "  Drivers/STM32L4xx_HAL_Driver/ - STM32 HAL drivers"
    echo "  Drivers/CMSIS/             - CMSIS headers"
    echo ""
else
    echo -e "${RED}======================================================================"
    echo -e "ERROR: Download verification failed with $ERRORS errors"
    echo -e "======================================================================${NC}"
    exit 1
fi

