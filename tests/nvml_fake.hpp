#pragma once

namespace nvml_test {
enum class Fault { None, Init, MissingDevice, Lost, FieldLost, Uninitialized, DriverStopped,
                   Legacy, NoEnforcedLimit, LimitLost, BadValues, OldField, FutureField, BadMemory, InclusiveMemory };
struct Calls {
    Fault fault=Fault::None;
    long long wallUs=0;
    void (*onFields)()=nullptr;
    void (*onTemperature)()=nullptr;
    int legacyTemperature=0,legacyMemory=0;
    int configured=0,enforced=0;
    int init=0, shutdown=0, handles=0, power=0, clocks=0, fans=0;
};
Calls &calls();
bool supportsFields();
bool supportsRequestedLimit();
bool supportsMemoryV2();
}
