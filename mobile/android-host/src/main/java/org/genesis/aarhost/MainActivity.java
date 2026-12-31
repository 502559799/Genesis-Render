package org.genesis.aarhost;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.widget.Toast;
import org.genesis.player.GenesisActivity;

public final class MainActivity extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        // The launcher can create another entry above the game when this task
        // was originally opened by a different intent (e.g. an IDE or ADB).
        Intent intent = getIntent();
        if (!isTaskRoot() && Intent.ACTION_MAIN.equals(intent.getAction())
                && intent.hasCategory(Intent.CATEGORY_LAUNCHER)) {
            finish();
            return;
        }
        setContentView(R.layout.main);
        findViewById(R.id.play).setOnClickListener(view -> {
            if (!GenesisActivity.launch(this)) {
                Toast.makeText(this, "请检查游戏包、arm64 和 Vulkan 1.1 支持", Toast.LENGTH_LONG).show();
            }
        });
        if (state == null && intent.getBooleanExtra("play", false)) findViewById(R.id.play).performClick();
    }
}
