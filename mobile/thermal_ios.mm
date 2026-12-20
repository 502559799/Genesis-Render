#include "platform_layer/mobile_performance.hpp"
#import <Foundation/Foundation.h>

namespace Genesis::Platform
{
    ThermalState readThermalState()
    {
        switch ([NSProcessInfo processInfo].thermalState)
        {
        case NSProcessInfoThermalStateNominal: return ThermalState::Normal;
        case NSProcessInfoThermalStateFair: return ThermalState::Warm;
        case NSProcessInfoThermalStateSerious: return ThermalState::Serious;
        case NSProcessInfoThermalStateCritical: return ThermalState::Critical;
        default: return ThermalState::Unknown;
        }
    }
}
