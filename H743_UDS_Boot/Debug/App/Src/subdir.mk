################################################################################
# Automatically-generated file. Do not edit!
# Toolchain: GNU Tools for STM32 (14.3.rel1)
################################################################################

# Add inputs and outputs from these tool invocations to the build variables 
C_SRCS += \
../App/Src/can_if.c \
../App/Src/crc32.c \
../App/Src/flash_if.c \
../App/Src/uds_runtime.c \
../App/Src/uds_server.c \
../App/Src/update_manager.c 

OBJS += \
./App/Src/can_if.o \
./App/Src/crc32.o \
./App/Src/flash_if.o \
./App/Src/uds_runtime.o \
./App/Src/uds_server.o \
./App/Src/update_manager.o 

C_DEPS += \
./App/Src/can_if.d \
./App/Src/crc32.d \
./App/Src/flash_if.d \
./App/Src/uds_runtime.d \
./App/Src/uds_server.d \
./App/Src/update_manager.d 


# Each subdirectory must supply rules for building sources it contributes
App/Src/%.o App/Src/%.su App/Src/%.cyclo: ../App/Src/%.c App/Src/subdir.mk
	arm-none-eabi-gcc "$<" -mcpu=cortex-m7 -std=gnu11 -g3 -DDEBUG -DUSE_PWR_LDO_SUPPLY -DUSE_HAL_DRIVER -DSTM32H743xx -DUDS_CUSTOM_MILLIS=1 -DUDS_TP_MTU=256 -c -I../Core/Inc -I../App/Inc -I../Middleware/Port/Inc -I../../Shared/Inc -I../../ThirdParty/iso14229 -I../Drivers/STM32H7xx_HAL_Driver/Inc -I../Drivers/STM32H7xx_HAL_Driver/Inc/Legacy -I../Drivers/CMSIS/Device/ST/STM32H7xx/Include -I../Drivers/CMSIS/Include -O0 -ffunction-sections -fdata-sections -Wall -fstack-usage -fcyclomatic-complexity -MMD -MP -MF"$(@:%.o=%.d)" -MT"$@" --specs=nano.specs -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -o "$@"

clean: clean-App-2f-Src

clean-App-2f-Src:
	-$(RM) ./App/Src/can_if.cyclo ./App/Src/can_if.d ./App/Src/can_if.o ./App/Src/can_if.su ./App/Src/crc32.cyclo ./App/Src/crc32.d ./App/Src/crc32.o ./App/Src/crc32.su ./App/Src/flash_if.cyclo ./App/Src/flash_if.d ./App/Src/flash_if.o ./App/Src/flash_if.su ./App/Src/uds_runtime.cyclo ./App/Src/uds_runtime.d ./App/Src/uds_runtime.o ./App/Src/uds_runtime.su ./App/Src/uds_server.cyclo ./App/Src/uds_server.d ./App/Src/uds_server.o ./App/Src/uds_server.su ./App/Src/update_manager.cyclo ./App/Src/update_manager.d ./App/Src/update_manager.o ./App/Src/update_manager.su

.PHONY: clean-App-2f-Src

