package com.example.breakcore6d

import android.net.Uri
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import com.example.breakcore6d.ui.SequencerScreen

class MainActivity : ComponentActivity() {

    private val seq = SeqNative()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            MaterialTheme {
                BreakcoreApp(seq)
            }
        }
    }

    override fun onStop() {
        seq.stopSeq()
        super.onStop()
    }
}

@Composable
private fun BreakcoreApp(seq: SeqNative) {
    val context = LocalContext.current
    var status by remember { mutableStateOf("ready") }

    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri == null) return@rememberLauncherForActivityResult
        val bytes = context.contentResolver.openInputStream(uri)?.use { it.readBytes() }
        if (bytes == null) {
            status = "could not read file"
            return@rememberLauncherForActivityResult
        }
        status = if (seq.loadWavBytes(bytes)) {
            "loaded ${uri.lastPathSegment ?: "file"}"
        } else {
            "not a supported WAV (PCM 8/16/24/32 or float)"
        }
    }

    SequencerScreen(
        native = seq,
        status = status,
        onStatus = { status = it },
        onLoadWav = { picker.launch(arrayOf("audio/*")) }
    )
}
