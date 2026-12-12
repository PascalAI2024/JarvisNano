package com.ingeniousdigital.jarvisnano.ui.screens

import android.content.ActivityNotFoundException
import android.content.Intent
import android.widget.Toast
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.ArrowBack
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.core.net.toUri
import com.ingeniousdigital.jarvisnano.R
import com.ingeniousdigital.jarvisnano.ui.components.NanoDial

@Composable
fun AboutScreen(onBack: () -> Unit) {
    val context = LocalContext.current
    val version = remember(context) {
        context.packageManager.getPackageInfo(context.packageName, 0).versionName
    }
    fun open(url: String) {
        try {
            context.startActivity(Intent(Intent.ACTION_VIEW, url.toUri()))
        } catch (_: ActivityNotFoundException) {
            Toast.makeText(context, "No browser available", Toast.LENGTH_SHORT).show()
        }
    }
    Column(
        Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(horizontal = 20.dp, vertical = 16.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        Row(Modifier.widthIn(max = 540.dp).fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Outlined.ArrowBack, "Back to settings") }
            Text(stringResource(R.string.nav_about), style = MaterialTheme.typography.titleLarge)
        }
        NanoDial(Modifier.widthIn(max = 480.dp).fillMaxWidth().height(176.dp))
        Text(stringResource(R.string.about_tagline), style = MaterialTheme.typography.headlineSmall,
            textAlign = TextAlign.Center)
        Text("JarvisNano  ·  $version", style = MaterialTheme.typography.labelSmall,
            color = MaterialTheme.colorScheme.primary)
        for (text in listOf(R.string.about_description, R.string.about_private)) {
            Text(stringResource(text), Modifier.widthIn(max = 460.dp),
                style = MaterialTheme.typography.bodyLarge, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        OutlinedButton(onClick = { open("https://github.com/PascalAI2024/JarvisNano") },
            modifier = Modifier.widthIn(max = 460.dp).fillMaxWidth()) {
            Text(stringResource(R.string.about_link_github))
        }
        TextButton(onClick = { open("https://ingeniousdigital.com") }) {
            Text(stringResource(R.string.about_link_igd))
        }
    }
}
