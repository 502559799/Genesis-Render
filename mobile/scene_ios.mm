#import <UIKit/UIKit.h>
#include "mobile_boot.hpp"
#include <SDL2/SDL_syswm.h>

// SDL 2 owns the UIWindow and the Metal view. UIKit can connect its single
// scene before SDL_main creates that window, or reconnect it after suspension.
// SDL already observes application notifications for pause/resume and memory.
@interface GenesisSceneDelegate : UIResponder <UIWindowSceneDelegate>
@end

namespace
{
    __weak UIWindowScene *playerScene;
    __weak UIWindow *playerWindow;

    void attachWindow()
    {
        UIWindow *window = playerWindow;
        UIWindowScene *scene = playerScene;
        if (!window || !scene) return;
        if (window.windowScene != scene) window.windowScene = scene;
        window.frame = scene.coordinateSpace.bounds;
        if (!window.hidden) [window makeKeyAndVisible];
        [window layoutIfNeeded];
    }
}

@implementation GenesisSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options
{
    if (![scene isKindOfClass:[UIWindowScene class]]) return;
    playerScene = (UIWindowScene *)scene;
    attachWindow();
}

- (void)sceneDidDisconnect:(UIScene *)scene
{
    if (playerScene == scene) playerScene = nil;
}
@end

namespace Genesis::Platform
{
    bool attachPlayerWindow(SDL_Window *window)
    {
        SDL_SysWMinfo info{};
        SDL_VERSION(&info.version);
        if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_UIKIT ||
            !info.info.uikit.window) return false;
        playerWindow = info.info.uikit.window;
        attachWindow();
        return true;
    }
}

namespace Genesis::Mobile
{
    // SDL_main owns a long-running loop. Drain UIKit and Metal temporaries
    // after startup and each tick, including ticks while suspended.
    bool inAutoreleasePool(void *context, bool (*run)(void *))
    {
        @autoreleasepool
        {
            return run(context);
        }
    }
}
