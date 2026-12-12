package com.ingeniousdigital.jarvisnano.ui.components

import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.foundation.layout.Box
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithCache
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.withTransform
import com.ingeniousdigital.jarvisnano.ui.theme.IgdPalette
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.sin

/**
 * A presence indicator, not a recording or a panel mirror. Only the phase
 * drives the animation. All geometry is drawn in a 240-unit coordinate space.
 */
@Composable
fun NanoDial(
    modifier: Modifier,
    active: Boolean = false,
    muted: Boolean = false,
    searching: Boolean = false,
) {
    val motion = rememberInfiniteTransition(label = "Nano")
    val cycle = motion.animateFloat(
        0f, 1f,
        infiniteRepeatable(tween(5600, easing = LinearEasing), RepeatMode.Restart),
        label = "Blink and breathe",
    )
    val light = if (muted) IgdPalette.Amber else IgdPalette.Cyan
    val deep = if (muted) Color(0xFFDB6914) else Color(0xFF009EDA)
    Box(
        modifier.drawWithCache {
            val factor = size.minDimension / 240f
            val halo = Brush.radialGradient(
                listOf(deep.copy(alpha = .32f), deep.copy(alpha = .10f), Color.Transparent),
                Offset.Zero, 157f,
            )
            val bezel = Brush.linearGradient(
                listOf(Color(0xFF7997AE), Color(0xFF16293B), Color(0xFF41677E), Color(0xFF050D19)),
                Offset(-76f, -76f), Offset(76f, 76f),
            )
            val glass = Brush.radialGradient(
                listOf(Color(0xFF102C42), Color(0xFF051421), Color(0xFF01050B)),
                Offset(-21f, -65f), 144f,
            )
            val iris = Brush.verticalGradient(
                listOf(Color(0xFFF2FFFF), light, deep), -41f, 11f,
            )
            val bloom = Brush.radialGradient(
                listOf(light.copy(alpha = .75f), deep.copy(alpha = .15f), Color.Transparent),
                Offset.Zero, 43f,
            )
            val marks = List(72) { n ->
                val angle = n * PI / 36.0
                Offset(cos(angle).toFloat(), sin(angle).toFloat())
            }
            val field = (size.width / (2f * factor * 12f)).toInt()
            onDrawBehind {
                val phase = cycle.value
                val wave = phase * 6.2831855f
                val blink = (abs(phase - .74f) * 49f).coerceIn(.10f, 1f)
                val origin = center
                withTransform({
                    translate(origin.x, origin.y)
                    scale(factor, factor, Offset.Zero)
                }) {
                    drawCircle(halo, 157f, Offset.Zero)
                    for (x in -field..field) for (y in -7..7) {
                        if (x * x + y * y > 107) {
                            drawCircle(light.copy(alpha = .17f), .75f, Offset(x * 12f, y * 12f))
                        }
                    }
                    drawCircle(bezel, 103f, Offset.Zero)
                    drawCircle(Color(0xFF030B14), 101.5f, Offset.Zero)
                    for ((n, unit) in marks.withIndex()) {
                        val major = n % 6 == 0
                        drawLine(
                            if (major) light else Color(0xFF375065),
                            unit * (if (major) 91f else 94.5f), unit * 98f,
                            if (major) 1.8f else 1f, StrokeCap.Round,
                        )
                    }
                    drawCircle(bezel, 88f, Offset.Zero)
                    drawCircle(glass, 87f, Offset.Zero)
                    for (i in 0..1) {
                        val start = i * 180f - 43f + if (searching) phase * 1080f else 0f
                        drawArc(light, start, 86f, false, Offset(-108f, -108f), Size(216f, 216f),
                            alpha = .83f + sin(wave) * .15f, style = Stroke(2.5f, cap = StrokeCap.Round))
                        val x = if (i == 0) -32f else 32f
                        val height = (if (muted) 10f else 47f * blink)
                        withTransform({
                            translate(x + sin(wave) * 2f, -16f + cos(wave * 2f) * 2f)
                            scale(.82f, height / 36f, Offset.Zero)
                        }) {
                            drawCircle(bloom, 43f, Offset.Zero)
                        }
                        drawRoundRect(
                            iris, Offset(x - 11f + sin(wave) * 2f, -16f + cos(wave * 2f) * 2f - height / 2f),
                            Size(22f, height), CornerRadius(11f),
                        )
                    }
                    // The 19 strokes form a quiet smile, opening into a wave during a turn.
                    for (n in -9..9) {
                        val power = if (muted) 0f else if (active) 12f else 2.8f
                        val envelope = 1f - abs(n) / 10f
                        val h = 1.9f + envelope * power * (.55f + .45f * sin(wave * 6f + n * .9f))
                        val y = 37f - n * n * .115f + sin(wave * 2f)
                        drawLine(light, Offset(n * 4.4f, y - h), Offset(n * 4.4f, y + h), 3f, StrokeCap.Round)
                    }
                }
            }
        },
    )
}
