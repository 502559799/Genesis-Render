package org.genesis.player;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Process;
import android.view.InputDevice;
import android.view.KeyEvent;
import java.io.IOException;
import java.io.InputStream;
import java.util.Arrays;
import org.libsdl.app.SDLActivity;

/** Full-screen Android entry point for the single game in assets/genesis/boot.gpkg. */
public final class GenesisActivity extends SDLActivity {
    /** Open or resume the game in the host task. Call on the UI thread. */
    public static boolean launch(Activity host) {
        if (!Process.is64Bit() || !Arrays.asList(Build.SUPPORTED_64_BIT_ABIS).contains("arm64-v8a")
                || !host.getPackageManager().hasSystemFeature(PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x00401000)) {
            return false;
        }
        try (InputStream game = host.getAssets().open("genesis/boot.gpkg")) {
            if (game.read() < 0) return false;
        } catch (IOException missing) {
            return false;
        }
        // A host screen can cover a paused player. SDL owns one Android window,
        // so resume that Activity without discarding intervening host screens.
        host.startActivity(new Intent(host, GenesisActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT));
        return true;
    }

    @Override protected String[] getLibraries() {
        return new String[] {"SDL2", "genesis_player"};
    }

    @Override protected String getMainSharedObject() {
        // SDL reopens the already loaded library. With extractNativeLibs=false
        // it resides inside the APK and nativeLibraryDir has no corresponding file.
        return "libgenesis_player.so";
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        // SDLSurface consumes keyboard events before Activity.onBackPressed.
        // Preserve SDL's handling of mouse buttons mapped to BACK.
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK && !event.isFromSource(InputDevice.SOURCE_MOUSE)) {
            if (event.getAction() == KeyEvent.ACTION_UP && !event.isCanceled()) finish();
            return true;
        }
        return super.dispatchKeyEvent(event);
    }
}
