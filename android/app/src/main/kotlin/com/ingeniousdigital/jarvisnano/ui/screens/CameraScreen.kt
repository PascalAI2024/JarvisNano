package com.ingeniousdigital.jarvisnano.ui.screens

import androidx.compose.animation.Crossfade
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Shuffle
import androidx.compose.material3.Button
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.res.imageResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.ingeniousdigital.jarvisnano.App
import com.ingeniousdigital.jarvisnano.R
import com.ingeniousdigital.jarvisnano.data.DeviceRepository
import com.ingeniousdigital.jarvisnano.data.NanoException
import com.ingeniousdigital.jarvisnano.data.NanoExpressions
import com.ingeniousdigital.jarvisnano.data.glassText
import kotlin.math.roundToInt
import kotlin.random.Random
import kotlinx.coroutines.launch

// Each theme occupies two rows of eight frames from the firmware host preview.
private val accents = listOf(
    Color(0xFF5CE8FF), Color(0xFFFFD694), Color(0xFF98F0CA),
    Color(0xFF91A9FF), Color(0xFFFF8F8C), Color(0xFFD1A0FF), Color(0xFFB6C4FF)
)

@Composable
private fun Pose(atlas: ImageBitmap, index: Int, modifier: Modifier) {
    Canvas(modifier.clip(CircleShape)) {
        val tile = atlas.width / 8
        drawImage(
            image = atlas,
            srcOffset = IntOffset(index % 8 * tile, index / 8 * tile),
            srcSize = IntSize(tile, tile),
            dstSize = IntSize(size.width.roundToInt(), size.height.roundToInt()),
            filterQuality = FilterQuality.Medium
        )
    }
}

private fun Modifier.choice(selected: Boolean, color: Color, enabled: Boolean, choose: () -> Unit): Modifier {
    val shape = RoundedCornerShape(15.dp)
    return clip(shape)
        .background(if (selected) color.copy(alpha = 0.13f) else Color.White.copy(alpha = 0.045f))
        .then(if (selected) Modifier.border(1.dp, color, shape) else Modifier)
        .selectable(selected, enabled, Role.RadioButton, choose)
}

/** The former camera tab is now the expression studio. No network calls until Send. */
@Composable
fun CameraScreen(repository: DeviceRepository, onConnect: () -> Unit) {
    val nano = App.get().nanoClient
    val bluetooth = App.get().bleClient
    val link = bluetooth.state.collectAsState().value
    val selectedHost = repository.manualOverride.collectAsState().value
    val paired = if (link.active) link.ready else nano.hasToken && selectedHost == nano.host
    val scope = rememberCoroutineScope()
    val focus = LocalFocusManager.current
    val scheme = MaterialTheme.colorScheme
    val type = MaterialTheme.typography
    val atlas = ImageBitmap.imageResource(R.drawable.nano_expressions)
    val themes = NanoExpressions.themes
    val moods = NanoExpressions.moods
    var theme by rememberSaveable { mutableIntStateOf(0) }
    var mood by rememberSaveable { mutableIntStateOf(0) }
    var caption by remember { mutableStateOf("") }
    var sending by remember { mutableStateOf(false) }
    val index = theme * moods.size + mood
    val name = moods[mood].replaceFirstChar { it.uppercase() }
    val accent = accents[theme]
    val id = NanoExpressions.id(themes[theme], moods[mood])
    val captionLimit = if (link.ready) (link.payloadLimit - id.length - 2).coerceIn(0, 32) else 32
    val clean = remember(caption, captionLimit) { glassText(caption, captionLimit) }
    var error by remember(index, caption, selectedHost, link.session) { mutableStateOf<String?>(null) }
    var accepted by remember(index, caption, selectedHost, link.session) { mutableStateOf(false) }

    Column(Modifier.fillMaxSize().padding(horizontal = 20.dp)) {
        Column(
            Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(vertical = 16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Studio", Modifier.weight(1f), style = type.headlineMedium, fontWeight = FontWeight.SemiBold)
                Text("${themes.size * moods.size} expressions", style = type.bodyMedium, color = scheme.onSurfaceVariant)
            }
            Row(
                Modifier.fillMaxWidth().background(
                    Brush.linearGradient(listOf(accent.copy(alpha = 0.19f), scheme.surface)),
                    RoundedCornerShape(20.dp)
                ).padding(16.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(16.dp)
            ) {
                Crossfade(index, animationSpec = tween(180), label = "Expression") { current ->
                    Pose(
                        atlas, current,
                        Modifier.size(128.dp).border(1.dp, accent.copy(alpha = 0.75f), CircleShape).padding(4.dp)
                    )
                }
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                    Text(themes[theme].uppercase(), style = type.labelMedium, color = accent)
                    Text(name, style = type.titleLarge, fontWeight = FontWeight.SemiBold)
                    Text(clean.ifEmpty { "Plays for 6 seconds" }, style = type.bodyMedium, color = scheme.onSurfaceVariant)
                    TextButton(
                        onClick = {
                            val count = moods.size * themes.size
                            val next = (index + Random.nextInt(1, count)) % count
                            theme = next / moods.size
                            mood = next % moods.size
                        },
                        enabled = !sending
                    ) {
                        Icon(Icons.Rounded.Shuffle, null, Modifier.size(18.dp), tint = accent)
                        Text("Shuffle", Modifier.padding(start = 6.dp), color = accent)
                    }
                }
            }
            Text("Theme", style = type.titleMedium)
            Column(Modifier.selectableGroup(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                listOf(0..2, 3..themes.lastIndex).forEach { row ->
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        row.forEach { i ->
                            Row(
                                Modifier.weight(1f).choice(i == theme, accents[i], !sending) { theme = i }
                                    .heightIn(min = 48.dp).padding(4.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp, Alignment.CenterHorizontally)
                            ) {
                                Pose(atlas, i * moods.size + mood, Modifier.size(26.dp))
                                Text(themes[i], style = type.labelMedium, color = if (theme == i) accent else scheme.onSurface)
                            }
                        }
                    }
                }
            }
            Text("Mood", style = type.titleMedium)
            Column(Modifier.selectableGroup(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                moods.indices.chunked(4).forEach { row ->
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        row.forEach { i ->
                            Column(
                                Modifier.weight(1f).choice(i == mood, accent, !sending) { mood = i }.padding(vertical = 8.dp),
                                horizontalAlignment = Alignment.CenterHorizontally,
                                verticalArrangement = Arrangement.spacedBy(4.dp)
                            ) {
                                Pose(atlas, theme * moods.size + i, Modifier.size(42.dp))
                                Text(
                                    moods[i].replaceFirstChar { it.uppercase() },
                                    style = type.labelSmall, textAlign = TextAlign.Center,
                                    color = if (i == mood) accent else scheme.onSurface
                                )
                            }
                        }
                    }
                }
            }
        }
        Column(Modifier.fillMaxWidth().padding(vertical = 10.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            val hint = error ?: when {
                link.active && !link.ready -> link.label
                accepted -> "Nano accepted $name."
                caption.trim() != clean -> if (clean.isBlank()) "Nano will show the expression without a caption."
                    else "On Nano · $clean"
                !paired -> "Pair in Settings to send an expression."
                link.ready -> "Send over Bluetooth"
                else -> "Send over Wi-Fi"
            }
            Text(
                hint, Modifier.semantics { liveRegion = LiveRegionMode.Polite },
                style = type.bodySmall,
                color = if (error != null) scheme.error else if (accepted) scheme.secondary else scheme.onSurfaceVariant
            )
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                OutlinedTextField(
                    value = caption,
                    onValueChange = { caption = it.take(32) },
                    label = { Text("Caption") },
                    placeholder = { Text("Optional") },
                    suffix = { Text("${caption.length}/32", style = type.labelSmall) },
                    singleLine = true,
                    enabled = !sending,
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(16.dp)
                )
                Button(
                    enabled = !sending && (!link.active || link.ready),
                    onClick = {
                        focus.clearFocus()
                        if (!paired) {
                            onConnect()
                        } else {
                            sending = true
                            accepted = false
                            error = null
                            scope.launch {
                                try {
                                    // A queued tap cannot follow a reconnect or change transports.
                                    if (link != bluetooth.state.value ||
                                        (!link.active && selectedHost != nano.host)
                                    ) throw NanoException("Nano connection changed. Try again.")
                                    if (link.active) {
                                        bluetooth.sendExpression(id, clean)
                                    } else {
                                        nano.sendExpression(id, clean)
                                    }
                                    accepted = true
                                } catch (e: NanoException) {
                                    error = e.message
                                } finally {
                                    sending = false
                                }
                            }
                        }
                    },
                    modifier = Modifier.heightIn(min = 50.dp)
                ) { Text(if (!paired) "Pair Nano" else if (sending) "Sending…" else "Send") }
            }
        }
    }
}
