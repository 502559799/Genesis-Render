#include "platform_layer/mobile_viewport.hpp"
#include <SDL2/SDL_system.h>
#include <jni.h>

namespace Genesis::Platform
{
    namespace
    {
        // SDL runs the game off the UI thread. Use WindowMetrics (API 30+)
        // instead of traversing Activity views or depending on SDLActivity internals.
        SafeArea readMetrics(JNIEnv *env, SDL_Window *window, MobileViewport canvas)
        {
            auto method = [&](jobject obj, const char *name, const char *signature) -> jmethodID {
                if (env->ExceptionCheck() || !obj) return nullptr;
                jclass cls = env->GetObjectClass(obj);
                return cls ? env->GetMethodID(cls, name, signature) : nullptr;
            };
            auto get = [&](jobject obj, const char *name, const char *signature) -> jobject {
                jmethodID id = method(obj, name, signature);
                return id ? env->CallObjectMethod(obj, id) : nullptr;
            };
            auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
            auto manager = get(activity, "getWindowManager", "()Landroid/view/WindowManager;");
            auto metrics = get(manager, "getCurrentWindowMetrics", "()Landroid/view/WindowMetrics;");
            auto bounds = get(metrics, "getBounds", "()Landroid/graphics/Rect;");
            auto width = method(bounds, "width", "()I");
            auto height = method(bounds, "height", "()I");
            if (!width || !height) return canvas.fullArea();
            int w = 0, h = 0;
            SDL_GetWindowSize(window, &w, &h);
            // A system-fitted surface may already exclude the bars/cutout.
            if (env->CallIntMethod(bounds, width) != w || env->ExceptionCheck() ||
                env->CallIntMethod(bounds, height) != h || env->ExceptionCheck())
                return canvas.fullArea();

            auto insets = get(metrics, "getWindowInsets", "()Landroid/view/WindowInsets;");
            auto getInsets = method(insets, "getInsets", "(I)Landroid/graphics/Insets;");
            if (!getInsets) return canvas.fullArea();
            jclass type = env->FindClass("android/view/WindowInsets$Type");
            if (!type) return canvas.fullArea();
            auto mask = [&](const char *name) -> jint {
                auto id = env->GetStaticMethodID(type, name, "()I");
                return id ? env->CallStaticIntMethod(type, id) : 0;
            };
            const jint bars = mask("systemBars");
            if (env->ExceptionCheck() || !bars) return canvas.fullArea();
            const jint cutout = mask("displayCutout");
            if (env->ExceptionCheck() || !cutout) return canvas.fullArea();
            auto edges = env->CallObjectMethod(insets, getInsets, bars | cutout);
            if (env->ExceptionCheck() || !edges) return canvas.fullArea();
            auto cls = env->GetObjectClass(edges);
            auto edge = [&](const char *name) -> jint {
                if (!cls || env->ExceptionCheck()) return -1;
                auto id = env->GetFieldID(cls, name, "I");
                return id ? env->GetIntField(edges, id) : -1;
            };
            return canvas.fromInsets(w, h, edge("left"), edge("top"), edge("right"), edge("bottom"));
        }
    }

    SafeArea MobileViewport::safeArea(SDL_Window *window) const
    {
        if (!window || SDL_GetAndroidSDKVersion() < 30) return fullArea();
        auto *env = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
        if (!env || env->ExceptionCheck()) return fullArea();
        if (env->PushLocalFrame(32) < 0)
        {
            env->ExceptionClear();
            return fullArea();
        }
        auto area = readMetrics(env, window, *this);
        if (env->ExceptionCheck())
        {
            env->ExceptionClear();
            area = fullArea();
        }
        env->PopLocalFrame(nullptr);
        return area;
    }
}
