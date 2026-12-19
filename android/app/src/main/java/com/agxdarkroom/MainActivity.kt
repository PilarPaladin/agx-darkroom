package com.agxdarkroom

import android.Manifest
import android.content.pm.PackageManager
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CameraAlt
import androidx.compose.material.icons.filled.PhotoLibrary
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material3.Icon
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.core.content.ContextCompat
import androidx.lifecycle.viewmodel.compose.viewModel
import com.agxdarkroom.nativebridge.FilmStock
import com.agxdarkroom.ui.camera.CameraViewfinderScreen
import com.agxdarkroom.ui.darkroom.DarkroomScreen
import com.agxdarkroom.ui.darkroom.DarkroomViewModel
import com.agxdarkroom.ui.theme.AgxColors
import com.agxdarkroom.ui.theme.AgxDarkroomTheme
import com.agxdarkroom.ui.vault.VaultScreen
import java.io.File

private enum class AgxDestination(val label: String) {
    DARKROOM("Darkroom"),
    CAMERA("Camera"),
    VAULT("Vault")
}

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            AgxDarkroomTheme {
                AgxDarkroomRoot()
            }
        }
    }
}

@Composable
private fun AgxDarkroomRoot() {
    val context = LocalContext.current
    val darkroomViewModel: DarkroomViewModel = viewModel()

    var currentTab by remember { mutableStateOf(AgxDestination.DARKROOM) }
    var hasCameraPermission by remember {
        mutableStateOf(
            ContextCompat.checkSelfPermission(context, Manifest.permission.CAMERA) ==
                PackageManager.PERMISSION_GRANTED
        )
    }

    val permissionLauncher = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.RequestPermission()
    ) { granted ->
        hasCameraPermission = granted
    }

    // Yield background Auto-Develop GPU whenever user is inside foreground Darkroom
    LaunchedEffect(currentTab) {
        darkroomViewModel.onDarkroomVisibilityChanged(currentTab == AgxDestination.DARKROOM)
    }

    Scaffold(
        containerColor = AgxColors.PureBlack,
        bottomBar = {
            NavigationBar(
                containerColor = AgxColors.PureBlack,
                contentColor = AgxColors.WarmWhite
            ) {
                NavigationBarItem(
                    selected = currentTab == AgxDestination.DARKROOM,
                    onClick = { currentTab = AgxDestination.DARKROOM },
                    icon = { Icon(Icons.Default.Tune, contentDescription = "Darkroom") },
                    label = { Text("Darkroom") },
                    colors = NavigationBarItemDefaults.colors(
                        selectedIconColor = AgxColors.AmberSafelight,
                        selectedTextColor = AgxColors.AmberSafelight,
                        unselectedIconColor = AgxColors.MutedText,
                        unselectedTextColor = AgxColors.MutedText,
                        indicatorColor = AgxColors.SurfaceCard
                    )
                )
                NavigationBarItem(
                    selected = currentTab == AgxDestination.CAMERA,
                    onClick = { currentTab = AgxDestination.CAMERA },
                    icon = { Icon(Icons.Default.CameraAlt, contentDescription = "Camera") },
                    label = { Text("Camera") },
                    colors = NavigationBarItemDefaults.colors(
                        selectedIconColor = AgxColors.AmberSafelight,
                        selectedTextColor = AgxColors.AmberSafelight,
                        unselectedIconColor = AgxColors.MutedText,
                        unselectedTextColor = AgxColors.MutedText,
                        indicatorColor = AgxColors.SurfaceCard
                    )
                )
                NavigationBarItem(
                    selected = currentTab == AgxDestination.VAULT,
                    onClick = { currentTab = AgxDestination.VAULT },
                    icon = { Icon(Icons.Default.PhotoLibrary, contentDescription = "Vault") },
                    label = { Text("Vault") },
                    colors = NavigationBarItemDefaults.colors(
                        selectedIconColor = AgxColors.AmberSafelight,
                        selectedTextColor = AgxColors.AmberSafelight,
                        unselectedIconColor = AgxColors.MutedText,
                        unselectedTextColor = AgxColors.MutedText,
                        indicatorColor = AgxColors.SurfaceCard
                    )
                )
            }
        }
    ) { innerPadding ->
        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(AgxColors.PureBlack)
                .padding(innerPadding)
        ) {
            when (currentTab) {
                AgxDestination.DARKROOM -> DarkroomScreen(viewModel = darkroomViewModel)
                AgxDestination.CAMERA -> CameraViewfinderScreen(
                    hasCameraPermission = hasCameraPermission,
                    onRequestCameraPermission = { permissionLauncher.launch(Manifest.permission.CAMERA) }
                )
                AgxDestination.VAULT -> VaultScreen(
                    onOpenInDarkroom = { entity ->
                        darkroomViewModel.selectStock(FilmStock.fromId(entity.stockId))
                        darkroomViewModel.selectCropFactor(entity.cropFactor)
                        darkroomViewModel.loadDngFromPath(entity.dngPath, File(entity.dngPath).name)
                        currentTab = AgxDestination.DARKROOM
                    }
                )
            }
        }
    }
}
