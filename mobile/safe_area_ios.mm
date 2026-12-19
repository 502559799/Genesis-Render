#include "platform_layer/mobile_viewport.hpp"
#include <SDL2/SDL_syswm.h>
#import <UIKit/UIKit.h>

namespace Genesis::Platform
{
    SafeArea MobileViewport::safeArea(SDL_Window *window) const
    {
        if (!window || ![NSThread isMainThread]) return fullArea();
        if (@available(iOS 11.0, *))
        {
            SDL_SysWMinfo info{};
            SDL_VERSION(&info.version);
            if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_UIKIT) return fullArea();
            UIView *view = info.info.uikit.window.rootViewController.viewIfLoaded;
            if (!view.window) return fullArea();
            const CGSize size = view.bounds.size;
            const UIEdgeInsets insets = view.safeAreaInsets;
            return fromInsets(size.width, size.height, insets.left, insets.top, insets.right, insets.bottom);
        }
        return fullArea();
    }
}
