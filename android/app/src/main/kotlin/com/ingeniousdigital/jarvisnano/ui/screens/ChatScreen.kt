package com.ingeniousdigital.jarvisnano.ui.screens

import android.Manifest
import android.os.Build
import android.text.format.Formatter
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.ingeniousdigital.jarvisnano.llm.LlmBackend

@Composable
private fun LocalPanel(title: String, icon: ImageVector, content: @Composable ColumnScope.() -> Unit) {
    Surface(Modifier.fillMaxWidth(), shape = RoundedCornerShape(20.dp)) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Icon(icon, null, tint = MaterialTheme.colorScheme.primary)
                Text(title, style = MaterialTheme.typography.titleMedium)
            }
            content()
        }
    }
}

@Composable
private fun Detail(text: String) {
    Text(text, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
}

@Composable
fun ChatScreen(vm: LocalViewModel) {
    val link by vm.link.state.collectAsState()
    val modelPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) {
        it?.let(vm::install)
    }
    val speechPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) {
        it?.let(vm::installSpeech)
    }
    val permissions = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        if (it.values.all { granted -> granted }) vm.link.startScan()
        else vm.issue = "Allow nearby devices to find Nano. Older versions of Android require location for scanning."
    }
    val focus = LocalFocusManager.current
    val colors = MaterialTheme.colorScheme
    val hardware = if (Build.VERSION.SDK_INT >= 31 && Build.SOC_MODEL != Build.UNKNOWN)
        Build.SOC_MODEL else Build.MODEL
    val editable = !vm.busy && !vm.serving
    var remove by remember { mutableStateOf(false) }
    val snack = remember { SnackbarHostState() }
    LaunchedEffect(vm.issue, vm.info) {
        snack.currentSnackbarData?.dismiss()
        (vm.issue ?: vm.info)?.let {
            snack.showSnackbar(it, withDismissAction = true)
            vm.issue = null
            vm.info = null
        }
    }
    if (remove) AlertDialog(
        onDismissRequest = { remove = false },
        title = { Text("Remove model?") },
        text = { Text("This deletes the app’s copy. The file you imported stays in place.") },
        confirmButton = { TextButton({ remove = false; vm.delete() }, enabled = editable) { Text("Remove") } },
        dismissButton = { TextButton({ remove = false }) { Text("Cancel") } },
    )

    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.TopCenter) {
        Column(
            Modifier.widthIn(max = 600.dp).fillMaxWidth().verticalScroll(rememberScrollState())
                .padding(20.dp, 16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Text("Local AI", style = MaterialTheme.typography.headlineMedium, fontWeight = FontWeight.SemiBold)
            Detail("Run a model on this phone. Connect Nano over Bluetooth to ask from your desk.")
            if (vm.ready) LocalPanel("Ask on this phone", Icons.Outlined.AutoAwesome) {
                OutlinedTextField(
                    vm.input, { vm.input = it }, Modifier.fillMaxWidth(), maxLines = 4,
                    placeholder = { Text("Ask your local model…") },
                )
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Button({ focus.clearFocus(); vm.ask() }, enabled = !vm.busy && vm.input.isNotBlank()) {
                        Text("Ask")
                    }
                    TextButton(vm::clear, enabled = !vm.busy) { Text("Clear") }
                    if (vm.elapsed > 0) Detail("${vm.elapsed} ms")
                }
                if (vm.question.isNotBlank()) Detail(vm.question)
                if (vm.answer.isNotBlank()) {
                    SelectionContainer { Text(vm.answer) }
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        OutlinedButton(vm::listen, enabled = !vm.busy) { Text("Listen") }
                        if (link.ready || (!link.active && vm.paired)) {
                            TextButton(vm::send, enabled = !vm.busy) { Text("Send preview") }
                        }
                    }
                }
            }
            LocalPanel("Model", Icons.Outlined.Memory) {
                val installed = vm.model
                if (installed == null) {
                    Detail("Choose a trusted .litertlm file. Start with a small 4-bit model on CPU.")
                } else {
                    Text(installed.name, fontWeight = FontWeight.Medium)
                    Detail(Formatter.formatFileSize(LocalContext.current, installed.bytes) + "  ·  " + hardware)
                    Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        for (backend in LlmBackend.entries) {
                            FilterChip(vm.selected == backend, { vm.selected = backend },
                                label = { Text(backend.name) }, enabled = editable && !vm.ready)
                        }
                    }
                    if (vm.selected == LlmBackend.GPU) Detail("GPU support varies by phone and model. Try CPU if loading fails.")
                }
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    if (installed == null) {
                        Button({ modelPicker.launch(arrayOf("*/*")) }, enabled = editable) { Text("Import model") }
                    } else {
                        Button(vm::toggle, enabled = editable) { Text(if (vm.ready) "Unload" else "Load") }
                        if (!vm.ready) {
                            TextButton({ modelPicker.launch(arrayOf("*/*")) }, enabled = editable) { Text("Replace") }
                            IconButton({ remove = true }, enabled = editable) { Icon(Icons.Outlined.DeleteOutline, "Remove model") }
                        } else Text("Ready", color = colors.secondary)
                    }
                }
            }

            LocalPanel("Nano over Bluetooth", Icons.Outlined.Bluetooth) {
                Text(link.label, color = if (link.ready) colors.secondary else colors.primary)
                if (!link.active) {
                    Detail("Mute Nano. Hold BOOT for two seconds, release, then repeat while the code shows. Connect here and enter the new Bluetooth PIN.")
                    Button({
                        permissions.launch(if (Build.VERSION.SDK_INT >= 31)
                            arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
                        else arrayOf(Manifest.permission.ACCESS_FINE_LOCATION))
                    }) { Text("Connect") }
                    if (vm.paired) OutlinedButton(vm::switchRadio, enabled = !vm.busy) {
                        Text("Switch muted Nano via Wi-Fi")
                    }
                } else {
                    Detail("Swipe down on Nano to return to Wi-Fi. Keep this app open while serving.")
                    if (link.ready && vm.ready) {
                        OutlinedTextField(vm.shortcut, { vm.shortcut = it }, Modifier.fillMaxWidth(),
                            label = { Text("Tap shortcut") }, maxLines = 4)
                        if (vm.speechReady && link.payloadLimit >= 134) {
                            Detail("When Nano says hold BOOT, press and hold to speak. Release to send up to 8 seconds.")
                        } else if (link.payloadLimit < 134) Detail("This connection supports text only.")
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Text("Read replies on phone", Modifier.weight(1f))
                            Switch(vm.readAloud, { vm.readAloud = it })
                        }
                        Button(vm::serve, enabled = !vm.busy && (vm.serving || vm.shortcut.isNotBlank())) {
                            Text(if (vm.serving) "Stop serving" else "Serve Nano")
                        }
                        Detail("Tap Nano for your shortcut. It receives a short preview of each reply. Full text stays here.")
                    } else if (link.ready) Detail("Studio is ready. Load a model to serve Nano.")
                    OutlinedButton(vm.link::disconnect) { Text("Disconnect") }
                }
            }
            LocalPanel("Offline speech", Icons.Outlined.GraphicEq) {
                if (vm.speechReady) {
                    Text("US English installed", color = colors.secondary)
                    TextButton(vm::removeSpeech, enabled = editable) { Text("Remove speech pack") }
                } else {
                    Detail("Optional for push-to-talk. Import the original Vosk small US English 0.15 ZIP. Audio comes from Nano’s microphone.")
                    OutlinedButton({ speechPicker.launch(arrayOf("*/*")) }, enabled = editable) { Text("Import speech pack") }
                }
            }
            Spacer(Modifier.height(if (vm.busy) 90.dp else 4.dp))
        }
        if (vm.busy) Surface(Modifier.align(Alignment.BottomCenter).widthIn(max = 600.dp),
            color = colors.surfaceVariant, shape = RoundedCornerShape(14.dp)) {
            Column(Modifier.padding(16.dp, 6.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(vm.operation, Modifier.weight(1f))
                    TextButton(vm::stop) { Text("Stop") }
                }
                val progress = vm.progress
                if (progress == null) LinearProgressIndicator(Modifier.fillMaxWidth())
                else LinearProgressIndicator(progress = { progress }, modifier = Modifier.fillMaxWidth())
            }
        }
        SnackbarHost(snack, Modifier.align(Alignment.BottomCenter))
    }
}
