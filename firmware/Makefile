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
#   make                        # product (default) -> build/firmware.elf/.hex/.map
#   make product                # same as make
#   make compat                 # compat -> build-compat/firmware-compat.*
#   make size                   # size of the default product build
#   make size-compat            # size of the compat build
#   make USB_IDENTITY=compat size
#   make clean
#   make IWDG=0                 # compile out the independent watchdog
#   make DEBUG_FREEZE=0         # keep IWDG running while a debugger halts the core
#   make BUILD_DIR=out USB_IDENTITY=compat
#
# USB_IDENTITY selects the brand/USB identity at compile time:
#   product (default) Juxi strings, placeholder 0x1209:0x0001, bare UID96
#   compat            WeAct strings, ST 0x0483:0x5740, serial prefix "B2"
# See Source/App/juxi_brand.h and docs/10 for the compliance implications.
#
# HAL timebase: Source/Core/Src contains stm32g4xx_hal_timebase_tim.c and no
# stm32g4xx_hal_timebase_rtc.c. CubeIDE therefore compiles the TIM15 variant
# only; this Makefile does the same. Do not add the RTC variant: both define
# HAL_InitTick()/HAL_SuspendTick() and would conflict at link time.

SRC_DIR      := Source
USB_IDENTITY ?= product
PREFIX       ?= arm-none-eabi-

ifeq ($(USB_IDENTITY),product)
BUILD_DIR ?= build
TARGET    := firmware
C_DEFS_IDENTITY := -DUSB_IDENTITY_PRODUCT=1
else ifeq ($(USB_IDENTITY),compat)
BUILD_DIR ?= build-compat
TARGET    := firmware-compat
C_DEFS_IDENTITY := -DUSB_IDENTITY_PRODUCT=0
else
$(error USB_IDENTITY must be 'product' or 'compat', got '$(USB_IDENTITY)')
endif

CC      := $(PREFIX)gcc
AS      := $(PREFIX)gcc -x assembler-with-cpp
OBJCOPY := $(PREFIX)objcopy
SIZE    := $(PREFIX)size

# Debug configuration from Source/.cproject. DEBUG is defined there as well.
C_DEFS := -DUSE_HAL_DRIVER -DSTM32G431xx -DDEBUG $(C_DEFS_IDENTITY)

ifeq ($(IWDG),0)
C_DEFS += -DJUXI_IWDG_ENABLE=0
else
C_DEFS += -DJUXI_IWDG_ENABLE=1
endif

# [Phase 21] Debugger halt: keep IWDG frozen by default. Production builds can
# pass DEBUG_FREEZE=0 so the watchdog keeps running while the core is halted.
DEBUG_FREEZE ?= 1
C_DEFS += -DJUXI_IWDG_DEBUG_FREEZE=$(DEBUG_FREEZE)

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

# [Phase 29] Variant switches (USB_IDENTITY/IWDG/DEBUG_FREEZE) only change
# CFLAGS, so without this stamp `make IWDG=0` after a normal build would say
# "Nothing to be done" and silently reuse objects from the other variant.
# The stamp content is the full compile command; every object depends on it,
# so a variant change forces a rebuild (and an unchanged build stays cached).
BUILD_CONFIG := $(BUILD_DIR)/.build-config

.DEFAULT_GOAL := all

.PHONY: all clean size size-compat product compat FORCE

FORCE:

$(BUILD_CONFIG): FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(CC) $(CFLAGS)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

all: $(BUILD_DIR)/$(TARGET).elf $(BUILD_DIR)/$(TARGET).hex

# Recursive so that the identity-specific BUILD_DIR/TARGET defaults above
# apply. Command-line variables (IWDG, BUILD_DIR, ...) are inherited.
product:
	$(MAKE) USB_IDENTITY=product

compat:
	$(MAKE) USB_IDENTITY=compat

size-compat:
	$(MAKE) USB_IDENTITY=compat size

$(BUILD_DIR)/%.o: %.c Makefile $(BUILD_CONFIG)
	@mkdir -p $(dir $@)
	$(CC) -c $(CFLAGS) $< -o $@

$(BUILD_DIR)/%.o: %.s Makefile $(BUILD_CONFIG)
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
