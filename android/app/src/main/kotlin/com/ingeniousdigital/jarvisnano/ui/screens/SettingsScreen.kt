package com.ingeniousdigital.jarvisnano.ui.screens

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Info
import androidx.compose.material.icons.outlined.Visibility
import androidx.compose.material.icons.outlined.VisibilityOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import com.ingeniousdigital.jarvisnano.App
import com.ingeniousdigital.jarvisnano.R
import com.ingeniousdigital.jarvisnano.data.ConnectionState
import com.ingeniousdigital.jarvisnano.data.DeviceRepository
import com.ingeniousdigital.jarvisnano.data.NanoException
import com.ingeniousdigital.jarvisnano.ui.components.ActionRow
import com.ingeniousdigital.jarvisnano.ui.components.Tile
import com.ingeniousdigital.jarvisnano.ui.components.TileRow
import kotlinx.coroutines.launch

private enum class Confirmation { Rotate, Forget }

@Composable
fun SettingsScreen(repository: DeviceRepository, onAbout: () -> Unit, onConnected: () -> Unit) {
    val nano = App.get().nanoClient
    val connection by repository.connection.collectAsState()
    val scope = rememberCoroutineScope()
    val focus = LocalFocusManager.current
    val colors = MaterialTheme.colorScheme
    var savedHost by remember { mutableStateOf(nano.host) }
    var host by remember { mutableStateOf(savedHost) }
    var useCode by remember { mutableStateOf(savedHost.isEmpty()) }
    var editing by remember { mutableStateOf(savedHost.isEmpty()) }
    var legacy by remember { mutableStateOf(false) }
    // Pairing credentials never enter the Activity state bundle.
    var credential by remember { mutableStateOf("") }
    var visible by remember { mutableStateOf(false) }
    var busy by remember { mutableStateOf(false) }
    var error by remember { mutableStateOf<String?>(null) }
    var confirmation by remember { mutableStateOf<Confirmation?>(null) }

    fun reset() {
        credential = ""
        visible = false
        error = null
        host = savedHost
        editing = savedHost.isEmpty()
        useCode = editing
    }

    fun submit(action: Confirmation? = null) {
        if (busy) return
        focus.clearFocus()
        busy = true
        error = null
        scope.launch {
            try {
                when {
                    action == Confirmation.Forget -> nano.clearSettings()
                    useCode -> nano.pair(host, credential, rotate = action == Confirmation.Rotate)
                    else -> nano.saveSettings(host, credential)
                }
                savedHost = nano.host
                repository.setManualHost(savedHost.ifEmpty { null })
                reset()
                if (savedHost.isNotEmpty()) onConnected()
            } catch (e: NanoException) {
                if (useCode && e.status == 409 && action == null) confirmation = Confirmation.Rotate
                else error = e.message
            } finally {
                busy = false
            }
        }
    }

    Column(
        Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(horizontal = 20.dp, vertical = 16.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Column(Modifier.widthIn(max = 540.dp).fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(14.dp)) {
            Text("Settings", Modifier.semantics { heading() }, style = MaterialTheme.typography.headlineMedium)
            if (!editing) {
                val online = (connection as? ConnectionState.Connected)?.host == savedHost
                Tile("Your Nano", accent = if (online) colors.secondary else colors.onSurfaceVariant) {
                    TileRow("Address", savedHost, monospaceValue = true)
                    TileRow("Connection", when {
                        online -> "Online"
                        connection == ConnectionState.Searching -> "Connecting…"
                        else -> "Offline"
                    })
                    Spacer(Modifier.size(10.dp))
                    Button(
                        onClick = { repository.setManualHost(savedHost); onConnected() },
                        enabled = !busy, modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp),
                    ) { Text(if (online) "Open Cockpit" else "Reconnect") }
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                        TextButton(onClick = { editing = true }, enabled = !busy) { Text("Edit pairing") }
                        TextButton(onClick = { confirmation = Confirmation.Forget }, enabled = !busy) {
                            Text("Forget Nano", color = colors.error)
                        }
                    }
                }
            } else {
                Tile(if (savedHost.isEmpty()) "Pair Nano" else "Edit pairing", accent = colors.primary) {
                    Hint("Join the same trusted Wi-Fi as Nano. Your local connection uses unencrypted HTTP.")
                    Spacer(Modifier.size(10.dp))
                    OutlinedTextField(
                        value = host, onValueChange = { host = it; error = null },
                        label = { Text("Nano IP address") },
                        supportingText = { Text("Find JarvisNano in your router’s device list.") },
                        enabled = !busy, singleLine = true, modifier = Modifier.fillMaxWidth(),
                        shape = MaterialTheme.shapes.small,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri, imeAction = ImeAction.Next),
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        for (code in listOf(true, false)) {
                            FilterChip(
                                selected = useCode == code,
                                enabled = !busy,
                                onClick = {
                                    if (useCode != code) {
                                        useCode = code
                                        visible = false
                                        credential = ""
                                        error = null
                                    }
                                },
                                label = { Text(if (code) "Device code" else "Token") },
                            )
                        }
                    }
                    Hint(when {
                        useCode -> "Hold BOOT on Nano for 2 seconds, then release. Enter the six digits on the display within 60 seconds."
                        savedHost.isEmpty() -> "Use the existing pairing token to keep other clients connected."
                        else -> "Leave blank to keep the saved token for this address."
                    })
                    Spacer(Modifier.size(10.dp))
                    val ready = !busy && host.isNotBlank() && when {
                        useCode -> credential.length == 6
                        else -> credential.isNotBlank() || host.trim() == savedHost
                    }
                    OutlinedTextField(
                        value = credential,
                        onValueChange = {
                            credential = if (useCode) it.filter { digit -> digit in '0'..'9' }.take(6) else it
                            error = null
                        },
                        modifier = Modifier.fillMaxWidth(), singleLine = true, enabled = !busy,
                        shape = MaterialTheme.shapes.small,
                        label = { Text(if (useCode) "Six-digit code" else "Pairing token") },
                        keyboardOptions = KeyboardOptions(
                            keyboardType = if (useCode) KeyboardType.NumberPassword else KeyboardType.Password,
                            imeAction = ImeAction.Done,
                        ),
                        keyboardActions = KeyboardActions(onDone = { if (ready) submit() }),
                        visualTransformation = if (visible) VisualTransformation.None else PasswordVisualTransformation(),
                        trailingIcon = {
                            IconButton(onClick = { visible = !visible }) {
                                Icon(
                                    if (visible) Icons.Outlined.VisibilityOff else Icons.Outlined.Visibility,
                                    if (visible) "Hide credential" else "Show credential",
                                )
                            }
                        },
                    )
                    Spacer(Modifier.size(14.dp))
                    Button(
                        onClick = { submit() }, enabled = ready,
                        modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp),
                    ) {
                        if (busy) CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                        else Text(if (useCode) "Pair Nano" else "Save and connect")
                    }
                    if (savedHost.isNotEmpty()) {
                        TextButton(onClick = { reset() }, enabled = !busy, modifier = Modifier.fillMaxWidth()) {
                            Text("Cancel")
                        }
                    }
                }
            }
            error?.let {
                Text(it, Modifier.semantics { liveRegion = LiveRegionMode.Polite },
                    color = colors.error, style = MaterialTheme.typography.bodyMedium)
            }
            ActionRow(stringResource(R.string.nav_about), Icons.Outlined.Info, onClick = onAbout)
            if (savedHost.isEmpty()) {
                TextButton(onClick = { legacy = !legacy }, enabled = !busy) {
                    Text(if (legacy) "Hide older devices" else "Older devices", color = colors.onSurfaceVariant)
                }
                if (legacy && !busy) LegacySettings(repository)
            }
        }
    }
    confirmation?.let { action ->
        val forget = action == Confirmation.Forget
        AlertDialog(
            onDismissRequest = { confirmation = null },
            title = { Text(if (forget) "Forget this Nano?" else "Replace the pairing token?") },
            text = {
                Text(if (forget) "This removes the saved address and token from this phone. Other clients stay connected."
                    else "Nano is already paired. Replacing the token disconnects other clients. Use the existing token instead to keep them connected.")
            },
            confirmButton = {
                TextButton(onClick = { confirmation = null; submit(action) }) {
                    Text(if (forget) "Forget" else "Replace token", color = colors.error)
                }
            },
            dismissButton = { TextButton(onClick = { confirmation = null }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun Hint(text: String) {
    Text(text, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
}
