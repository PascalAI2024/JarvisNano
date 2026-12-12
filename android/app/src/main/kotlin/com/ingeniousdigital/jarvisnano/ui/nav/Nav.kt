package com.ingeniousdigital.jarvisnano.ui.nav

import androidx.compose.foundation.layout.consumeWindowInsets
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.AutoAwesome
import androidx.compose.material.icons.outlined.Palette
import androidx.compose.material.icons.outlined.Settings
import androidx.compose.material.icons.outlined.Speed
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import androidx.navigation.NavGraph.Companion.findStartDestination
import androidx.navigation.compose.NavHost
import androidx.navigation.compose.composable
import androidx.navigation.compose.currentBackStackEntryAsState
import androidx.navigation.compose.rememberNavController
import com.ingeniousdigital.jarvisnano.R
import com.ingeniousdigital.jarvisnano.data.DeviceRepository
import com.ingeniousdigital.jarvisnano.ui.screens.AboutScreen
import com.ingeniousdigital.jarvisnano.ui.screens.CameraScreen
import com.ingeniousdigital.jarvisnano.ui.screens.ChatScreen
import com.ingeniousdigital.jarvisnano.ui.screens.CockpitScreen
import com.ingeniousdigital.jarvisnano.ui.screens.SettingsScreen
import com.ingeniousdigital.jarvisnano.ui.screens.LocalViewModel
import kotlinx.coroutines.flow.collect

private enum class Tab(val route: String, val labelRes: Int, val icon: ImageVector) {
    Cockpit("cockpit", R.string.nav_cockpit, Icons.Outlined.Speed),
    Chat("chat", R.string.nav_chat, Icons.Outlined.AutoAwesome),
    Studio("studio", R.string.nav_camera, Icons.Outlined.Palette),
    Settings("settings", R.string.nav_settings, Icons.Outlined.Settings),
}

// Settings shows live connection status. Studio and Local AI send explicit requests only.
internal fun needsCockpitPolling(route: String?, bluetoothActive: Boolean): Boolean =
    !bluetoothActive && (route == Tab.Cockpit.route || route == Tab.Settings.route)

@Composable
fun JarvisNanoNavHost(repository: DeviceRepository) {
    val vm: LocalViewModel = androidx.lifecycle.viewmodel.compose.viewModel()
    val ble by vm.link.state.collectAsState()
    val nav = rememberNavController()
    val backStack by nav.currentBackStackEntryAsState()
    val route = backStack?.destination?.route
    val colors = MaterialTheme.colorScheme
    val owner = LocalLifecycleOwner.current
    val manualHost by repository.manualOverride.collectAsState()

    // Share one poller across the two live tabs. Returning from another tab refreshes immediately.
    val poll = needsCockpitPolling(route, ble.active)
    LaunchedEffect(repository, owner, manualHost, poll) {
        if (!poll) return@LaunchedEffect
        owner.lifecycle.repeatOnLifecycle(Lifecycle.State.STARTED) {
            repository.observeCockpit().collect()
        }
    }

    fun show(tab: Tab) {
        if (route == "about") nav.popBackStack()
        if (route == tab.route || (route == "about" && tab == Tab.Settings)) return
        nav.navigate(tab.route) {
            popUpTo(nav.graph.findStartDestination().id) { saveState = true }
            launchSingleTop = true
            restoreState = true
        }
    }

    Scaffold(
        containerColor = colors.background,
        bottomBar = {
            NavigationBar(containerColor = colors.surface, tonalElevation = 0.dp) {
                Tab.entries.forEach { tab ->
                    NavigationBarItem(
                        selected = route == tab.route || (route == "about" && tab == Tab.Settings),
                        onClick = { show(tab) },
                        icon = { Icon(tab.icon, contentDescription = null) },
                        label = { Text(stringResource(tab.labelRes)) },
                        colors = NavigationBarItemDefaults.colors(
                            selectedIconColor = colors.primary,
                            selectedTextColor = colors.primary,
                            unselectedIconColor = colors.onSurfaceVariant,
                            unselectedTextColor = colors.onSurfaceVariant,
                            indicatorColor = colors.primaryContainer,
                        ),
                    )
                }
            }
        },
    ) { padding ->
        NavHost(
            navController = nav,
            startDestination = Tab.Cockpit.route,
            modifier = Modifier.padding(padding).consumeWindowInsets(padding).imePadding(),
        ) {
            composable(Tab.Cockpit.route) {
                CockpitScreen(
                    repository,
                    onConnect = { show(Tab.Settings) },
                    onChat = { show(Tab.Chat) },
                    onStudio = { show(Tab.Studio) },
                )
            }
            composable(Tab.Chat.route) { ChatScreen(vm) }
            composable(Tab.Studio.route) { CameraScreen(repository, onConnect = { show(Tab.Settings) }) }
            composable(Tab.Settings.route) {
                SettingsScreen(
                    repository,
                    onAbout = { nav.navigate("about") { launchSingleTop = true } },
                    onConnected = { nav.popBackStack(Tab.Cockpit.route, inclusive = false) },
                )
            }
            composable("about") { AboutScreen(onBack = { nav.popBackStack() }) }
        }
    }
}
