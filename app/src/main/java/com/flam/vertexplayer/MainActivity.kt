package com.flam.vertexplayer

import android.os.Bundle
import androidx.activity.enableEdgeToEdge
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import com.flam.vertex.VertexPlayerView

class MainActivity : AppCompatActivity() {
    private lateinit var player: VertexPlayerView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContentView(R.layout.activity_main)
        ViewCompat.setOnApplyWindowInsetsListener(findViewById(R.id.main)) { v, insets ->
            val systemBars = insets.getInsets(WindowInsetsCompat.Type.systemBars())
            v.setPadding(systemBars.left, systemBars.top, systemBars.right, systemBars.bottom)
            insets
        }
        player = findViewById(R.id.player)
        // Another demo asset can be picked with: adb shell am start -n
        // com.flam.vertexplayer/.MainActivity --es vrt test_hevc.vrt
        val asset = intent.getStringExtra("vrt") ?: "test.vrt"
        // test.vrt is stacked colour over an alpha matte; its H.264 header cannot say so.
        player.playAsset(asset, hasAlpha = asset == "test.vrt")
        // Until taps exist, other scenes can be reached for testing with --es scene <id>.
        intent.getStringExtra("scene")?.let { player.jumpToScene(it) }
    }

    override fun onResume() {
        super.onResume()
        player.onResume()
    }

    override fun onPause() {
        player.onPause()
        super.onPause()
    }
}