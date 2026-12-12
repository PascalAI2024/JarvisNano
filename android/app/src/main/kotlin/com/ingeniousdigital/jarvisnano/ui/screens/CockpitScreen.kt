package com.ingeniousdigital.jarvisnano.ui.screens

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Bluetooth
import androidx.compose.material.icons.outlined.Palette
import androidx.compose.material.icons.outlined.Wifi
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.dp
import com.ingeniousdigital.jarvisnano.App
import com.ingeniousdigital.jarvisnano.data.CockpitSource
import com.ingeniousdigital.jarvisnano.data.ConnectionState
import com.ingeniousdigital.jarvisnano.data.DeviceCockpit
import com.ingeniousdigital.jarvisnano.data.DeviceRepository
import com.ingeniousdigital.jarvisnano.ui.components.ActionRow
import com.ingeniousdigital.jarvisnano.ui.components.NanoDial
import com.ingeniousdigital.jarvisnano.ui.components.StatusOrb
import com.ingeniousdigital.jarvisnano.ui.components.Tile
import com.ingeniousdigital.jarvisnano.ui.components.TileRow
import com.ingeniousdigital.jarvisnano.ui.theme.IgdPalette

@Composable
fun CockpitScreen(
    repository: DeviceRepository,
    onConnect: () -> Unit,
    onChat: () -> Unit,
    onStudio: () -> Unit,
) {
    val link by App.get().bleClient.state.collectAsState()
    val connection by repository.connection.collectAsState()
    val snapshot by repository.cockpit.collectAsState()
    // The last Wi-Fi sample stays cached while Bluetooth suspends polling.
    val data = snapshot.takeIf { !link.active && connection is ConnectionState.Connected }
    val live = data?.takeIf { it.source == CockpitSource.CURRENT }
    val voice = live?.voice
    val searching = if (link.active) !link.ready else connection == ConnectionState.Searching
    val colors = MaterialTheme.colorScheme
    val dialHeight = (LocalConfiguration.current.screenHeightDp * .315f).coerceIn(164f, 282f).dp
    val (label, tint) = when {
        link.ready -> "Bluetooth" to colors.secondary
        link.active -> "Linking" to colors.primary
        connection is ConnectionState.Connected -> "Wi-Fi" to colors.secondary
        connection is ConnectionState.Failed -> "Offline" to IgdPalette.Amber
        searching -> "Connecting" to colors.primary
        else -> "Unpaired" to colors.onSurfaceVariant
    }

    LazyColumn(
        modifier = Modifier.fillMaxWidth(),
        contentPadding = PaddingValues(horizontal = 20.dp, vertical = 16.dp),
        verticalArrangement = Arrangement.spacedBy(14.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        item {
            Row(
                Modifier.widthIn(max = 600.dp).fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Text(
                    buildAnnotatedString {
                        append("Jarvis")
                        withStyle(SpanStyle(color = colors.primary)) { append("Nano") }
                    },
                    modifier = Modifier.weight(1f).semantics { heading() },
                    style = MaterialTheme.typography.headlineMedium,
                )
                Surface(color = tint.copy(alpha = .10f), shape = CircleShape) {
                    Row(Modifier.padding(horizontal = 12.dp, vertical = 7.dp),
                        verticalAlignment = Alignment.CenterVertically) {
                        StatusOrb(7, tint)
                        Spacer(Modifier.size(7.dp))
                        Text(label, color = tint, style = MaterialTheme.typography.labelMedium)
                    }
                }
            }
        }
        item {
            Column(
                Modifier.widthIn(max = 600.dp).fillMaxWidth(),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                NanoDial(
                    Modifier.fillMaxWidth().height(dialHeight),
                    active = voice?.capturing == true || voice?.phase.equals("speaking", ignoreCase = true),
                    muted = voice?.privacyPaused == true,
                    searching = searching,
                )
                Spacer(Modifier.size(8.dp))
                val title = when {
                    link.ready -> "Nano connected"
                    link.active -> "Bluetooth pairing"
                    voice?.privacyPaused == true -> "Microphone muted"
                    voice != null -> voice.phase.replaceFirstChar { it.uppercase() }
                    data != null -> "Legacy device"
                    searching -> "Connecting to Nano"
                    connection is ConnectionState.Failed -> "Nano is offline"
                    else -> "Connect your Nano"
                }
                val description = when {
                    link.ready -> "Studio is ready. Wi-Fi readings are paused."
                    link.active -> link.label
                    live != null -> when (live.brain.voiceRoute) {
                        "cloud_gemini" -> if (live.voice.wsConnected) "Gemini Live connected" else "Gemini Live disconnected"
                        "private_wifi" -> "Private Wi-Fi session"
                        else -> "Voice on Nano"
                    }
                    data != null -> "This firmware reports network details only."
                    searching -> "Checking your device over Wi-Fi…"
                    connection is ConnectionState.Failed -> "Check your Wi-Fi settings or connect over Bluetooth in Local AI."
                    else -> "Connect over Bluetooth in Local AI or pair over Wi-Fi for live readings."
                }
                Text(title, style = MaterialTheme.typography.headlineSmall, textAlign = TextAlign.Center)
                Spacer(Modifier.size(5.dp))
                Text(
                    description, Modifier.widthIn(max = 320.dp),
                    color = colors.onSurfaceVariant, style = MaterialTheme.typography.bodyMedium,
                    textAlign = TextAlign.Center,
                )
            }
        }
        if (data == null) {
            item {
                Column(Modifier.widthIn(max = 600.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    if (link.ready) {
                        ActionRow("Studio", Icons.Outlined.Palette, "Send expressions and messages over Bluetooth.", onClick = onStudio)
                    }
                    ActionRow(
                        "Local AI", Icons.Outlined.Bluetooth,
                        when {
                            link.ready -> "Serve a model from this phone or disconnect."
                            link.active -> "Finish pairing or cancel the connection."
                            else -> "Connect via Bluetooth or import a .litertlm model to chat on this phone."
                        },
                        colors.tertiary, onChat,
                    )
                    if (!link.active) {
                        ActionRow(
                            if (connection == ConnectionState.Disconnected) "Pair over Wi-Fi" else "Wi-Fi settings",
                            Icons.Outlined.Wifi,
                            if (connection is ConnectionState.Failed) "Check the address and pairing token on your network."
                            else "See microphone status, display speed and signal strength.",
                            onClick = onConnect,
                        )
                    }
                }
            }
        } else {
            if (live != null) {
                item { Telemetry(live) }
                item {
                    Column(Modifier.widthIn(max = 600.dp)) {
                        ActionRow("Studio", Icons.Outlined.Palette, "Send an expression or message.", onClick = onStudio)
                    }
                }
            }
            item { DeviceDetails(data) }
        }
    }
}

@Composable
private fun Telemetry(data: DeviceCockpit) {
    val colors = MaterialTheme.colorScheme
    val uptime = data.uptimeMs / 1000
    val elapsed = when {
        uptime >= 3600 -> "${uptime / 3600}h ${uptime / 60 % 60}m"
        uptime >= 60 -> "${uptime / 60}m ${uptime % 60}s"
        else -> "${uptime}s"
    }
    val signal = if (data.network.connected && data.network.rssi < 0) "${data.network.rssi} dBm" else "—"
    Surface(Modifier.widthIn(max = 600.dp).fillMaxWidth(), color = colors.surface, shape = MaterialTheme.shapes.large) {
        Row(Modifier.padding(horizontal = 6.dp, vertical = 16.dp)) {
            for ((label, value) in listOf("Wi-Fi" to signal, "Display" to "${data.display.actualFps} fps", "Uptime" to elapsed)) {
                Column(Modifier.weight(1f), horizontalAlignment = Alignment.CenterHorizontally) {
                    Text(value, style = MaterialTheme.typography.titleMedium, textAlign = TextAlign.Center)
                    Text(label, color = colors.onSurfaceVariant, style = MaterialTheme.typography.bodySmall)
                }
            }
        }
    }
}

@Composable
private fun DeviceDetails(data: DeviceCockpit) {
    Column(Modifier.widthIn(max = 600.dp), verticalArrangement = Arrangement.spacedBy(14.dp)) {
        if (data.source == CockpitSource.CURRENT) {
            val voice = data.voice
            val agent = data.agent
            if (agent.active || data.brain.surfaceActive) {
                Tile("On Nano", accent = IgdPalette.Violet) {
                    if (data.brain.surfaceActive) {
                        TileRow(data.brain.surfaceKind.replaceFirstChar { it.uppercase() }, data.brain.surfaceTitle)
                    }
                    if (agent.active) {
                        TileRow("Task", agent.title ?: agent.taskId ?: "Active")
                        agent.state?.let { TileRow("State", it) }
                        agent.progress?.let { TileRow("Progress", "$it%") }
                        agent.summary?.takeIf { it.isNotBlank() }?.let { Text(it, style = MaterialTheme.typography.bodyMedium) }
                        agent.evidence.forEach { TileRow(it.label, it.state) }
                    }
                }
            }
            Tile("Voice", accent = if (voice.privacyPaused) IgdPalette.Amber else IgdPalette.Cyan) {
                TileRow("Microphone", when {
                    voice.privacyPaused -> "Muted"
                    voice.capturing -> "Capturing"
                    else -> "Idle"
                })
                TileRow("Voice armed", if (voice.voiceArmed) "Yes" else "No")
                TileRow("Always ready", if (voice.alwaysReady) "Yes" else "No")
                TileRow("Mic RMS", "%.1f".format(voice.micRms))
                TileRow("Speech starts", voice.vadStarts.toString())
            }
            Tile("Display & touch") {
                val panel = data.display
                TileRow("Presenter", panel.init)
                TileRow("Face request → applied", "${panel.requestedFace} → ${panel.appliedFace}")
                TileRow("Frame flushes", panel.flushCompletions.toString())
                TileRow("Flush errors", panel.flushErrors.toString())
                TileRow("Touch events", data.touch.events.toString())
                if (data.touch.events > 0) {
                    val last = data.touch.last
                    TileRow("Last touch", "${last.kind} (${last.x}, ${last.y})")
                }
                TileRow("Control shade", if (data.touch.shadeOpen) "Open" else "Closed")
                val test = data.touch.panelTouchChallenge
                if (test.active || test.pending || test.verified) {
                    TileRow("Touch check", if (test.verified) "Verified" else "${test.correctRounds} correct")
                }
                TileRow("Next agent revision", agent.nextRevision.toString())
            }
        }
        Tile("Network") {
            TileRow("Wi-Fi", if (data.network.connected) "Connected" else "Disconnected")
            TileRow("IP address", data.network.ip.ifBlank { "—" }, monospaceValue = true)
        }
    }
}
