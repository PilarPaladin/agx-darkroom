package com.agxdarkroom.ui.theme

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp

object AgxColors {
    val PureBlack = Color(0xFF000000)
    val ElevatedDark = Color(0xFF0E0E10)
    val SurfaceCard = Color(0xFF16161A)
    val BorderSubtle = Color(0xFF28282E)
    val AmberSafelight = Color(0xFFFFB300)
    val AmberDim = Color(0xFF664800)
    val WarmWhite = Color(0xFFF5EFE6)
    val MutedText = Color(0xFF9A958E)
    val CyanAccent = Color(0xFF38BDF8)
    val MagentaAccent = Color(0xFFF472B6)
    val YellowAccent = Color(0xFFFACC15)
    val ThermalOk = Color(0xFF34D399)
    val ThermalWarn = Color(0xFFF59E0B)
    val ThermalHot = Color(0xFFEF4444)
}

private val AgxDarkColorScheme = darkColorScheme(
    primary = AgxColors.AmberSafelight,
    onPrimary = AgxColors.PureBlack,
    primaryContainer = AgxColors.AmberDim,
    onPrimaryContainer = AgxColors.WarmWhite,
    secondary = AgxColors.CyanAccent,
    onSecondary = AgxColors.PureBlack,
    background = AgxColors.PureBlack,
    onBackground = AgxColors.WarmWhite,
    surface = AgxColors.PureBlack,
    onSurface = AgxColors.WarmWhite,
    surfaceVariant = AgxColors.SurfaceCard,
    onSurfaceVariant = AgxColors.MutedText,
    outline = AgxColors.BorderSubtle
)

private val AgxTypography = Typography(
    titleMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.SemiBold,
        fontSize = 15.sp,
        letterSpacing = 0.2.sp
    ),
    labelMedium = TextStyle(
        fontFamily = FontFamily.Monospace,
        fontWeight = FontWeight.Medium,
        fontSize = 11.sp,
        letterSpacing = 0.4.sp
    ),
    labelSmall = TextStyle(
        fontFamily = FontFamily.Monospace,
        fontWeight = FontWeight.Normal,
        fontSize = 10.sp
    ),
    bodySmall = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontSize = 12.sp
    )
)

@Composable
fun AgxDarkroomTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = AgxDarkColorScheme,
        typography = AgxTypography,
        content = content
    )
}
