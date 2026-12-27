#pragma once
#include <string>

namespace Genesis::Mobile
{
    bool prepare(std::string &root, std::string &package);

#if defined(__APPLE__)
    bool inAutoreleasePool(void *context, bool (*run)(void *));
#endif

    template<class Tick>
    bool runStep(Tick tick)
    {
#if defined(__APPLE__)
        return inAutoreleasePool(&tick, [](void *ctx) { return (*static_cast<Tick *>(ctx))(); });
#else
        return tick();
#endif
    }
}
