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
        // test.vrt is stacked colour over an alpha matte; its H.264 header cannot say so.
        player.playAsset("test.vrt", hasAlpha = true)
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