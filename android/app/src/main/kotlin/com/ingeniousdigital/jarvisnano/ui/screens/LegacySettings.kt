package com.ingeniousdigital.jarvisnano.ui.screens

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material3.Button
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import com.ingeniousdigital.jarvisnano.data.CockpitSource
import com.ingeniousdigital.jarvisnano.data.NanoException
import com.ingeniousdigital.jarvisnano.data.nanoHost
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import com.ingeniousdigital.jarvisnano.data.ConfigGroup
import com.ingeniousdigital.jarvisnano.data.ConnectionState
import com.ingeniousdigital.jarvisnano.data.DeviceConfig
import com.ingeniousdigital.jarvisnano.data.DeviceRepository
import com.ingeniousdigital.jarvisnano.ui.components.Tile
import kotlinx.coroutines.launch

/** Only the retired /api/status fallback exposes the old configuration editor. */
@Composable
internal fun LegacySettings(repository: DeviceRepository) {
    val connection by repository.connection.collectAsState()
    val manual by repository.manualOverride.collectAsState()
    val snapshot by repository.cockpit.collectAsState()
    var host by remember { mutableStateOf(manual.orEmpty()) }
    var message by remember { mutableStateOf<String?>(null) }
    Tile("Older devices") {
        Text(
            "For ESP-Claw firmware only. Discover a device on trusted Wi-Fi or enter its local address.",
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Spacer(Modifier.size(6.dp))
        OutlinedTextField(value = host, onValueChange = { host = it; message = null },
            label = { Text("Legacy device address") }, singleLine = true, modifier = Modifier.fillMaxWidth())
        Spacer(Modifier.size(10.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton(onClick = {
                host = ""
                message = null
                repository.setManualHost(null)
                repository.startDiscovery()
            }) { Text("Discover") }
            Button(onClick = {
                try {
                    repository.setManualHost(nanoHost(host))
                    message = null
                } catch (e: NanoException) {
                    message = e.message
                }
            }, enabled = host.isNotBlank()) { Text("Connect") }
        }
        val state = when (connection) {
            is ConnectionState.Failed -> "No device found. Check your Wi-Fi and address."
            ConnectionState.Searching -> "Looking for a device…"
            else -> null
        }
        (message ?: state)?.let { Text(it, style = MaterialTheme.typography.bodyMedium) }
    }
    val target = (connection as? ConnectionState.Connected)?.host
    if (target != null && snapshot?.source == CockpitSource.LEGACY_STATUS) {
        androidx.compose.runtime.key(target) { LegacyEditor(repository) }
    }
}

@Composable
private fun LegacyEditor(repository: DeviceRepository) {
    var loaded by remember { mutableStateOf<DeviceConfig?>(null) }
    val edits = remember { mutableStateMapOf<String, String>() }
    val unmasked = remember { mutableStateMapOf<String, Boolean>() }
    val scope = rememberCoroutineScope()
    var status by remember { mutableStateOf<String?>(null) }
    var busy by remember { mutableStateOf(false) }
    LaunchedEffect(repository) {
        runCatching { repository.loadConfig() }
            .onSuccess { config ->
                loaded = config
                config.raw.forEach { (k, v) -> edits[k] = DeviceConfig.displayValue(v) }
            }
            .onFailure { status = "Could not read the legacy configuration." }
    }
    val config = loaded
    if (config != null) {
        ConfigGroup.entries.forEach { group ->
            val keys = config.raw.keys.filter { DeviceConfig.groupOf(it) == group }
            if (keys.isEmpty()) return@forEach
            Tile(title = group.label) {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    keys.sorted().forEach { key ->
                        ConfigField(
                            key, edits[key].orEmpty(), DeviceConfig.isSensitive(key), unmasked[key] == true,
                            onValueChange = { edits[key] = it },
                            onToggleVisibility = { unmasked[key] = unmasked[key] != true },
                        )
                    }
                }
            }
        }
        fun save(restart: Boolean) {
            val patch = DeviceConfig.buildConfigPatch(config, edits)
            if (patch.raw.isEmpty() && !restart) {
                status = "No changes to save."
                return
            }
            busy = true
            scope.launch {
                runCatching {
                    if (patch.raw.isNotEmpty()) {
                        repository.saveConfig(patch)
                        loaded = DeviceConfig.mergeConfig(config, patch)
                    }
                    if (restart) repository.restart()
                }.onSuccess { status = if (restart) "Restart requested." else "Changes saved." }
                    .onFailure { status = "Could not update this device." }
                busy = false
            }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Button(onClick = { save(false) }, enabled = !busy) { Text("Save") }
            OutlinedButton(onClick = { save(true) }, enabled = !busy) {
                Text(if (DeviceConfig.buildConfigPatch(config, edits).raw.isEmpty()) "Restart" else "Save and restart")
            }
        }
    }
    status?.let { Text(it, style = MaterialTheme.typography.bodyMedium) }
}

@Composable
private fun ConfigField(
    key: String,
    value: String,
    sensitive: Boolean,
    visible: Boolean,
    onValueChange: (String) -> Unit,
    onToggleVisibility: () -> Unit,
) {
    OutlinedTextField(
        value = value,
        onValueChange = onValueChange,
        label = { Text(key) },
        modifier = Modifier.fillMaxWidth(),
        singleLine = true,
        visualTransformation = if (sensitive && !visible) PasswordVisualTransformation() else VisualTransformation.None,
        trailingIcon = if (sensitive) {
            {
                IconButton(onClick = onToggleVisibility) {
                    Icon(
                        imageVector = if (visible) Icons.Filled.VisibilityOff else Icons.Filled.Visibility,
                        contentDescription = if (visible) "Hide" else "Show",
                    )
                }
            }
        } else null,
    )
}
