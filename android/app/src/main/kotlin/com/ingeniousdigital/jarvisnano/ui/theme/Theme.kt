package com.ingeniousdigital.jarvisnano.ui.theme

import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp

private val nanoColors = with(IgdPalette) {
    darkColorScheme(
        primary = Cyan, onPrimary = Background,
        primaryContainer = Color(0xFF0A3446), onPrimaryContainer = Cyan,
        secondary = Green, onSecondary = Background,
        secondaryContainer = Color(0xFF103737), onSecondaryContainer = Green,
        tertiary = Violet, onTertiary = Background,
        tertiaryContainer = Color(0xFF30264C), onTertiaryContainer = Violet,
        background = Background, onBackground = Foreground,
        surface = Surface, onSurface = Foreground,
        surfaceVariant = SurfaceElevated, onSurfaceVariant = ForegroundDim,
        surfaceContainerLowest = Background,
        surfaceContainerLow = Surface,
        surfaceContainer = Color(0xFF101D2E),
        surfaceContainerHigh = SurfaceElevated,
        surfaceContainerHighest = Color(0xFF1C3046),
        error = Red, onError = Background,
        errorContainer = Color(0xFF431D2C), onErrorContainer = Red,
        outline = Color(0xFF536B80), outlineVariant = Edge,
    )
}

private val nanoShapes = Shapes(
    extraSmall = RoundedCornerShape(8.dp),
    small = RoundedCornerShape(12.dp),
    medium = RoundedCornerShape(16.dp),
    large = RoundedCornerShape(20.dp),
    extraLarge = RoundedCornerShape(28.dp),
)

@Composable
fun JarvisNanoTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = nanoColors, typography = JarvisTypography, shapes = nanoShapes, content = content)
}
