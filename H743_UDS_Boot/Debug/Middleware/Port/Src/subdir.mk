################################################################################
# Automatically-generated file. Do not edit!
# Toolchain: GNU Tools for STM32 (14.3.rel1)
################################################################################

# Add inputs and outputs from these tool invocations to the build variables 
C_SRCS += \
../Middleware/Port/Src/fdcan_channel.c \
../Middleware/Port/Src/iso14229_stm32_fdcan.c \
../Middleware/Port/Src/iso14229_vendor_build.c \
../Middleware/Port/Src/uds_request_guard.c 

OBJS += \
./Middleware/Port/Src/fdcan_channel.o \
./Middleware/Port/Src/iso14229_stm32_fdcan.o \
./Middleware/Port/Src/iso14229_vendor_build.o \
./Middleware/Port/Src/uds_request_guard.o 

C_DEPS += \
./Middleware/Port/Src/fdcan_channel.d \
./Middleware/Port/Src/iso14229_stm32_fdcan.d \
./Middleware/Port/Src/iso14229_vendor_build.d \
./Middleware/Port/Src/uds_request_guard.d 


# Each subdirectory must supply rules for building sources it contributes
Middleware/Port/Src/%.o Middleware/Port/Src/%.su Middleware/Port/Src/%.cyclo: ../Middleware/Port/Src/%.c Middleware/Port/Src/subdir.mk
	arm-none-eabi-gcc "$<" -mcpu=cortex-m7 -std=gnu11 -g3 -DDEBUG -DUSE_PWR_LDO_SUPPLY -DUSE_HAL_DRIVER -DSTM32H743xx -DUDS_CUSTOM_MILLIS=1 -DUDS_TP_MTU=256 -c -I../Core/Inc -I../App/Inc -I../Middleware/Port/Inc -I../../Shared/Inc -I../../ThirdParty/iso14229 -I../Drivers/STM32H7xx_HAL_Driver/Inc -I../Drivers/STM32H7xx_HAL_Driver/Inc/Legacy -I../Drivers/CMSIS/Device/ST/STM32H7xx/Include -I../Drivers/CMSIS/Include -O0 -ffunction-sections -fdata-sections -Wall -fstack-usage -fcyclomatic-complexity -MMD -MP -MF"$(@:%.o=%.d)" -MT"$@" --specs=nano.specs -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -o "$@"

clean: clean-Middleware-2f-Port-2f-Src

clean-Middleware-2f-Port-2f-Src:
	-$(RM) ./Middleware/Port/Src/fdcan_channel.cyclo ./Middleware/Port/Src/fdcan_channel.d ./Middleware/Port/Src/fdcan_channel.o ./Middleware/Port/Src/fdcan_channel.su ./Middleware/Port/Src/iso14229_stm32_fdcan.cyclo ./Middleware/Port/Src/iso14229_stm32_fdcan.d ./Middleware/Port/Src/iso14229_stm32_fdcan.o ./Middleware/Port/Src/iso14229_stm32_fdcan.su ./Middleware/Port/Src/iso14229_vendor_build.cyclo ./Middleware/Port/Src/iso14229_vendor_build.d ./Middleware/Port/Src/iso14229_vendor_build.o ./Middleware/Port/Src/iso14229_vendor_build.su ./Middleware/Port/Src/uds_request_guard.cyclo ./Middleware/Port/Src/uds_request_guard.d ./Middleware/Port/Src/uds_request_guard.o ./Middleware/Port/Src/uds_request_guard.su

.PHONY: clean-Middleware-2f-Port-2f-Src

