package com.example.breakcore6d

import android.net.Uri
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import com.example.breakcore6d.ui.Breakcore6DPerformanceScreen
import kotlinx.coroutines.delay

class MainActivity : ComponentActivity() {

    private val native = NativeAudio()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            MaterialTheme {
                BreakcoreApp(native)
            }
        }
    }

    override fun onStart() {
        super.onStart()
        native.startEngine()     // no-op if the stream already exists
    }

    override fun onStop() {
        native.stopEngine()
        super.onStop()
    }
}

@Composable
private fun BreakcoreApp(native: NativeAudio) {
    val context = LocalContext.current
    var status by remember { mutableStateOf("ready") }
    var bpm by remember { mutableFloatStateOf(120f) }
    var peaks by remember { mutableStateOf(FloatArray(0)) }
    var starts by remember { mutableStateOf(FloatArray(0)) }

    // The break's waveform and slice grid are fetched until they exist. A new WAV
    // clears them, so this refills them.
    LaunchedEffect(Unit) {
        while (true) {
            if (peaks.isEmpty()) {
                peaks = native.getWaveformPeaks(256)
                starts = native.getSliceStarts()
            }
            delay(250L)
        }
    }

    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri == null) return@rememberLauncherForActivityResult
        val bytes = context.contentResolver.openInputStream(uri)?.use { it.readBytes() }
        if (bytes == null) {
            status = "could not read file"
            return@rememberLauncherForActivityResult
        }
        val ok = native.loadWavBytes(bytes, 1.35f)
        if (ok) {
            status = "loaded ${uri.lastPathSegment ?: "file"}"
            peaks = FloatArray(0)
            starts = FloatArray(0)
        } else {
            status = "not a supported WAV (PCM 8/16/24/32 or float)"
        }
    }

    Breakcore6DPerformanceScreen(
        waveformPeaks = peaks,
        sliceStartNorms = starts,
        bpm = bpm,
        onBpmChange = { bpm = it; native.setBpm(it) },
        pollTelemetry = { native.pollTelemetry(it) },
        onManualVectorTouch = { mx, my, mz, dt -> native.pushMagnetometer(mx, my, mz, dt) },
        onToggleChaosMode = { native.setChaosMode(it) },
        onToggleSynth = { native.setSynthEnabled(it) },
        onCycleMeter = { native.setMeter(it) },
        onLoadWavClick = { picker.launch(arrayOf("audio/*")) },
        onExportBounceClick = { status = "export is not implemented yet" },
        statusMessage = status
    )
}
