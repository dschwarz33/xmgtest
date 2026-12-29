#include "nvml_fake.hpp"
#include <nvml.h>

namespace nvml_test {
Calls &calls() {
    thread_local Calls current;
    return current;
}
bool supportsMemoryV2() {
#ifdef nvmlMemory_v2
    return true;
#else
    return false;
#endif
}
bool supportsRequestedLimit() {
#if defined(NVML_FI_DEV_POWER_CURRENT_LIMIT) && defined(NVML_FI_DEV_POWER_REQUESTED_LIMIT)
    return true;
#else
    return false;
#endif
}
bool supportsFields() {
#ifdef NVML_FI_DEV_POWER_CURRENT_LIMIT
    return true;
#else
    return false;
#endif
}
}

using namespace nvml_test;
extern "C" {
nvmlReturn_t nvmlInit_v2() {
    ++calls().init;
    return calls().fault==Fault::Init ? NVML_ERROR_DRIVER_NOT_LOADED : NVML_SUCCESS;
}
nvmlReturn_t nvmlShutdown() {
    ++calls().shutdown;
    return NVML_SUCCESS;
}
nvmlReturn_t nvmlDeviceGetHandleByIndex_v2(unsigned int index,nvmlDevice_t *result) {
    ++calls().handles;
    if (index!=0 || calls().fault==Fault::MissingDevice) return NVML_ERROR_NOT_FOUND;
    *result=reinterpret_cast<nvmlDevice_t>(&calls());
    return NVML_SUCCESS;
}
nvmlReturn_t nvmlDeviceGetPowerUsage(nvmlDevice_t device,unsigned int *power) {
    ++calls().power;
    if (device!=reinterpret_cast<nvmlDevice_t>(&calls())) return NVML_ERROR_INVALID_ARGUMENT;
    if (calls().fault==Fault::Lost) return NVML_ERROR_GPU_IS_LOST;
    *power=42'000;
    return NVML_SUCCESS;
}
nvmlReturn_t nvmlDeviceGetPowerManagementLimit(nvmlDevice_t,unsigned int *watts) {
    ++calls().configured;
    *watts=175'000;
    return NVML_SUCCESS;
}
nvmlReturn_t nvmlDeviceGetEnforcedPowerLimit(nvmlDevice_t,unsigned int *watts) {
    ++calls().enforced;
    if (calls().fault==Fault::NoEnforcedLimit) return NVML_ERROR_NOT_SUPPORTED;
    if (calls().fault==Fault::LimitLost) return NVML_ERROR_GPU_IS_LOST;
    *watts=calls().fault==Fault::BadValues ? 0 : 140'500;
    return NVML_SUCCESS;
}
#ifdef NVML_FI_DEV_POWER_CURRENT_LIMIT
nvmlReturn_t nvmlDeviceGetFieldValues(nvmlDevice_t,int count,nvmlFieldValue_t *values) {
    for (int i=0;i<count;++i) {
        auto &field=values[i];
        field.nvmlReturn=(i==0 && calls().fault==Fault::FieldLost)
            ? NVML_ERROR_GPU_IS_LOST : NVML_SUCCESS;
        field.timestamp=calls().wallUs-1000;
        if (field.fieldId==NVML_FI_DEV_POWER_INSTANT) {
            if (calls().fault==Fault::OldField) field.timestamp=calls().wallUs-60'000'000;
            if (calls().fault==Fault::FutureField) field.timestamp=calls().wallUs+1;
        }
        field.valueType=NVML_VALUE_TYPE_UNSIGNED_INT;
        field.value.uiVal=field.fieldId==NVML_FI_DEV_POWER_DEFAULT_LIMIT ? 95'000 : 115'000;
#ifdef NVML_FI_DEV_POWER_REQUESTED_LIMIT
        if (field.fieldId==NVML_FI_DEV_POWER_REQUESTED_LIMIT) field.value.uiVal=158'000;
#endif
    }
    if (calls().onFields) calls().onFields();
    return NVML_SUCCESS;
}
#endif
nvmlReturn_t nvmlDeviceGetMemoryInfo(nvmlDevice_t,nvmlMemory_t *mem) {
    ++calls().legacyMemory;
    constexpr auto mib=1024ULL*1024;
    mem->total=4096*mib;
    mem->free=2096*mib;
    mem->used=(calls().fault==Fault::BadMemory?5000:2000)*mib;
    return NVML_SUCCESS;
}
#ifdef nvmlMemory_v2
nvmlReturn_t nvmlDeviceGetMemoryInfo_v2(nvmlDevice_t,nvmlMemory_v2_t *mem) {
    if (calls().fault==Fault::Legacy) return NVML_ERROR_NOT_SUPPORTED;
    if (mem->version!=nvmlMemory_v2) return NVML_ERROR_INVALID_ARGUMENT;
    constexpr auto mib=1024ULL*1024;
    mem->total=4096*mib;
    mem->free=2096*mib;
    mem->reserved=444*mib;
    mem->used=(calls().fault==Fault::InclusiveMemory ? 2000 : 1556)*mib;
    if (calls().fault==Fault::BadMemory) mem->reserved=4097*mib;
    return NVML_SUCCESS;
}
#endif
nvmlReturn_t nvmlDeviceGetUtilizationRates(nvmlDevice_t,nvmlUtilization_t *usage) {
    usage->gpu=calls().fault==Fault::BadValues?111:90;
    return NVML_SUCCESS;
}
nvmlReturn_t nvmlDeviceGetTemperature(nvmlDevice_t,nvmlTemperatureSensors_t,unsigned int *temp) {
    ++calls().legacyTemperature;
    if (calls().onTemperature) calls().onTemperature();
    *temp=calls().fault==Fault::BadValues?256:52;
    return NVML_SUCCESS;
}
#ifdef nvmlTemperature_v1
nvmlReturn_t nvmlDeviceGetTemperatureV(nvmlDevice_t,nvmlTemperature_t *temp) {
    if (calls().fault==Fault::Legacy) return NVML_ERROR_NOT_SUPPORTED;
    if (temp->version!=nvmlTemperature_v1 || temp->sensorType!=NVML_TEMPERATURE_GPU)
        return NVML_ERROR_INVALID_ARGUMENT;
    if (calls().onTemperature) calls().onTemperature();
    temp->temperature=calls().fault==Fault::BadValues?-256:52;
    return NVML_SUCCESS;
}
#endif
// Deliberately provide only the old symbols, even with a recent header.
nvmlReturn_t nvmlDeviceGetCurrentClocksThrottleReasons(nvmlDevice_t,unsigned long long *flags) {
    *flags=0;
    return NVML_SUCCESS;
}
nvmlReturn_t nvmlDeviceGetSupportedClocksThrottleReasons(nvmlDevice_t,unsigned long long *mask) {
    *mask=nvmlClocksThrottleReasonSwThermalSlowdown;
    return NVML_SUCCESS;
}
nvmlReturn_t nvmlDeviceGetClockInfo(nvmlDevice_t,nvmlClockType_t,unsigned int *mhz) {
    ++calls().clocks;
    if (calls().fault==Fault::Uninitialized) return NVML_ERROR_UNINITIALIZED;
    if (calls().fault==Fault::DriverStopped) return NVML_ERROR_DRIVER_NOT_LOADED;
    *mhz=1'500;
    return NVML_SUCCESS;
}
nvmlReturn_t nvmlDeviceGetFanSpeed(nvmlDevice_t,unsigned int *) {
    ++calls().fans;
    return NVML_ERROR_NOT_SUPPORTED;
}
}
