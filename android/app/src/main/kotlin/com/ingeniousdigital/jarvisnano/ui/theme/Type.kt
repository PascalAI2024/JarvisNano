package com.ingeniousdigital.jarvisnano.ui.theme

import androidx.compose.material3.Typography
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp

private fun type(size: Int, height: Int, weight: FontWeight = FontWeight.Normal, tracking: Float = 0f) =
    TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = weight,
        fontSize = size.sp,
        lineHeight = height.sp,
        letterSpacing = tracking.sp,
    )

val JarvisTypography = Typography(
    displayLarge = type(40, 46, FontWeight.SemiBold, -1.2f),
    headlineLarge = type(32, 39, FontWeight.SemiBold, -0.8f),
    headlineMedium = type(28, 35, FontWeight.SemiBold, -0.7f),
    headlineSmall = type(24, 30, FontWeight.SemiBold, -0.5f),
    titleLarge = type(21, 28, FontWeight.SemiBold, -0.4f),
    titleMedium = type(16, 22, FontWeight.SemiBold, -0.15f),
    titleSmall = type(14, 20, FontWeight.SemiBold),
    bodyLarge = type(16, 23),
    bodyMedium = type(14, 20),
    bodySmall = type(12, 17),
    labelLarge = type(14, 20, FontWeight.SemiBold),
    labelMedium = type(12, 17, FontWeight.Medium, 0.2f),
    labelSmall = type(11, 16, FontWeight.Medium, 0.7f).copy(fontFamily = FontFamily.Monospace),
)
