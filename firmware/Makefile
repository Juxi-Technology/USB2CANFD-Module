# Juxi USB2CANFD firmware build (STM32G431CBT6)
#
# Source/ is the STM32CubeIDE project. This Makefile mirrors the CubeIDE Debug
# configuration: same source folders, include paths and defines. The only
# intentional difference is -O2 instead of the IDE's -O3.
#
# Toolchain:
#   Ubuntu/Debian: sudo apt-get install gcc-arm-none-eabi make
#   macOS:         brew install --cask gcc-arm-embedded
#
# Usage:
#   make                        # build/build/firmware.elf/.hex/.map
#   make size                   # arm-none-eabi-size
#   make clean
#   make USB_IDENTITY=product   # 0x1209:0x0001 placeholder identity
#   make IWDG=0                 # compile out the independent watchdog
#   make BUILD_DIR=build-product USB_IDENTITY=product
#
# HAL timebase: Source/Core/Src contains stm32g4xx_hal_timebase_tim.c and no
# stm32g4xx_hal_timebase_rtc.c. CubeIDE therefore compiles the TIM15 variant
# only; this Makefile does the same. Do not add the RTC variant: both define
# HAL_InitTick()/HAL_SuspendTick() and would conflict at link time.

SRC_DIR   := Source
BUILD_DIR ?= build
TARGET    := firmware
PREFIX    ?= arm-none-eabi-

CC      := $(PREFIX)gcc
AS      := $(PREFIX)gcc -x assembler-with-cpp
OBJCOPY := $(PREFIX)objcopy
SIZE    := $(PREFIX)size

# Debug configuration from Source/.cproject. DEBUG is defined there as well.
C_DEFS := -DUSE_HAL_DRIVER -DSTM32G431xx -DDEBUG

ifeq ($(IWDG),0)
C_DEFS += -DJUXI_IWDG_ENABLE=0
else
C_DEFS += -DJUXI_IWDG_ENABLE=1
endif

ifeq ($(USB_IDENTITY),product)
C_DEFS += -DUSB_IDENTITY_PRODUCT=1
else
C_DEFS += -DUSB_IDENTITY_PRODUCT=0
endif

CPU := -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard

C_INCLUDES := \
  -I$(SRC_DIR)/Core/Inc \
  -I$(SRC_DIR)/App \
  -I$(SRC_DIR)/Bsp \
  -I$(SRC_DIR)/USB_Device/App \
  -I$(SRC_DIR)/USB_Device/Target \
  -I$(SRC_DIR)/Drivers/STM32G4xx_HAL_Driver/Inc \
  -I$(SRC_DIR)/Drivers/STM32G4xx_HAL_Driver/Inc/Legacy \
  -I$(SRC_DIR)/Middlewares/Third_Party/FreeRTOS/Source/include \
  -I$(SRC_DIR)/Middlewares/Third_Party/FreeRTOS/Source/CMSIS_RTOS_V2 \
  -I$(SRC_DIR)/Middlewares/Third_Party/FreeRTOS/Source/portable/GCC/ARM_CM4F \
  -I$(SRC_DIR)/Middlewares/ST/STM32_USB_Device_Library/Core/Inc \
  -I$(SRC_DIR)/Middlewares/ST/STM32_USB_Device_Library/Class/CDC/Inc \
  -I$(SRC_DIR)/Drivers/CMSIS/Device/ST/STM32G4xx/Include \
  -I$(SRC_DIR)/Drivers/CMSIS/Include

OPT   ?= -O2
DEBUG ?= -g3

CFLAGS := $(CPU) $(C_DEFS) $(C_INCLUDES) $(OPT) $(DEBUG) \
          -std=gnu11 -Wall -Wextra \
          -ffunction-sections -fdata-sections -fstack-usage -MMD -MP

ASFLAGS := $(CPU) $(OPT) $(DEBUG) -Wall

LDSCRIPT := $(SRC_DIR)/STM32G431CBTX_FLASH.ld
LIBS     := -lc -lm -lnosys
LDFLAGS  := $(CPU) -T$(LDSCRIPT) \
            -Wl,-Map=$(BUILD_DIR)/$(TARGET).map,--cref \
            -Wl,--gc-sections -Wl,--print-memory-usage \
            -specs=nano.specs -specs=nosys.specs

# CubeIDE source entries are Core, App, Bsp, USB_Device, Drivers and
# Middlewares. The wildcards below mirror "compile everything in those
# folders", with one Phase 8 exception: Bsp/perf_counter.c and Bsp/printf.c are
# not referenced by any translation unit and are excluded here to keep the
# dead code out of the image. The files stay in the tree because the upstream
# CubeIDE project still lists them; see docs/10.
BSP_SOURCES := $(filter-out \
  $(SRC_DIR)/Bsp/perf_counter.c $(SRC_DIR)/Bsp/printf.c, \
  $(wildcard $(SRC_DIR)/Bsp/*.c))

C_SOURCES := \
  $(wildcard $(SRC_DIR)/Core/Src/*.c) \
  $(wildcard $(SRC_DIR)/App/*.c) \
  $(BSP_SOURCES) \
  $(wildcard $(SRC_DIR)/USB_Device/App/*.c) \
  $(wildcard $(SRC_DIR)/USB_Device/Target/*.c) \
  $(wildcard $(SRC_DIR)/Drivers/STM32G4xx_HAL_Driver/Src/*.c) \
  $(wildcard $(SRC_DIR)/Middlewares/Third_Party/FreeRTOS/Source/*.c) \
  $(wildcard $(SRC_DIR)/Middlewares/Third_Party/FreeRTOS/Source/CMSIS_RTOS_V2/*.c) \
  $(SRC_DIR)/Middlewares/Third_Party/FreeRTOS/Source/portable/GCC/ARM_CM4F/port.c \
  $(SRC_DIR)/Middlewares/Third_Party/FreeRTOS/Source/portable/MemMang/heap_4.c \
  $(wildcard $(SRC_DIR)/Middlewares/ST/STM32_USB_Device_Library/Core/Src/*.c) \
  $(wildcard $(SRC_DIR)/Middlewares/ST/STM32_USB_Device_Library/Class/CDC/Src/*.c)

ASM_SOURCES := $(SRC_DIR)/Core/Startup/startup_stm32g431cbtx.s

OBJECTS := $(addprefix $(BUILD_DIR)/,$(C_SOURCES:.c=.o) $(ASM_SOURCES:.s=.o))
DEPS    := $(OBJECTS:.o=.d)

.PHONY: all clean size

all: $(BUILD_DIR)/$(TARGET).elf $(BUILD_DIR)/$(TARGET).hex

$(BUILD_DIR)/%.o: %.c Makefile
	@mkdir -p $(dir $@)
	$(CC) -c $(CFLAGS) $< -o $@

$(BUILD_DIR)/%.o: %.s Makefile
	@mkdir -p $(dir $@)
	$(AS) -c $(ASFLAGS) $< -o $@

$(BUILD_DIR)/$(TARGET).elf: $(OBJECTS) $(LDSCRIPT) Makefile
	$(CC) $(OBJECTS) $(LDFLAGS) $(LIBS) -o $@
	$(SIZE) $@

$(BUILD_DIR)/$(TARGET).hex: $(BUILD_DIR)/$(TARGET).elf
	$(OBJCOPY) -O ihex $< $@

size: $(BUILD_DIR)/$(TARGET).elf
	$(SIZE) $<

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)
