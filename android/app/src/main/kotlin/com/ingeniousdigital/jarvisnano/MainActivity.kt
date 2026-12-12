package com.ingeniousdigital.jarvisnano

import android.graphics.Color
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.Surface
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import com.ingeniousdigital.jarvisnano.ui.nav.JarvisNanoNavHost
import com.ingeniousdigital.jarvisnano.ui.theme.JarvisNanoTheme

class MainActivity : ComponentActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.dark(Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.dark(Color.TRANSPARENT),
        )

        setContent {
            val app = remember { App.get() }

            JarvisNanoTheme {
                Surface(modifier = Modifier.fillMaxSize()) {
                    JarvisNanoNavHost(
                        repository = app.deviceRepository,
                    )
                }
            }
        }
    }
}
