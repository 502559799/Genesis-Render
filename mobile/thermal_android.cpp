#include "platform_layer/mobile_performance.hpp"
#include <SDL2/SDL_system.h>
#include <jni.h>

namespace Genesis::Platform
{
    ThermalState readThermalState()
    {
        if (SDL_GetAndroidSDKVersion() < 29) return ThermalState::Unknown;
        auto *env = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
        if (!env || env->ExceptionCheck()) return ThermalState::Unknown;
        if (env->PushLocalFrame(8) < 0)
        {
            env->ExceptionClear();
            return ThermalState::Unknown;
        }
        // Do not retain an Activity across Android configuration changes.
        auto query = [&]() -> int {
            auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
            if (!activity || env->ExceptionCheck()) return -1;
            auto cls = env->GetObjectClass(activity);
            if (!cls) return -1;
            auto service = env->GetMethodID(cls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
            if (!service) return -1;
            auto name = env->NewStringUTF("power");
            if (!name) return -1;
            auto power = env->CallObjectMethod(activity, service, name);
            if (env->ExceptionCheck() || !power) return -1;
            auto type = env->GetObjectClass(power);
            if (!type) return -1;
            auto status = env->GetMethodID(type, "getCurrentThermalStatus", "()I");
            return status ? env->CallIntMethod(power, status) : -1;
        };
        int value = query();
        if (env->ExceptionCheck())
        {
            env->ExceptionClear();
            value = -1;
        }
        env->PopLocalFrame(nullptr);
        return androidThermalState(value);
    }
}
