package com.example.breakcore6d.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay
import com.example.breakcore6d.SeqNative

private val Cyan = Color(0xFF00F5D4)
private val Crimson = Color(0xFFFF0055)
private val PanelBg = Color(0xFF0F1117)
private val CellBg = Color(0xFF0B0D13)
private val Line = Color(0xFF1F2433)
private val Dim = Color(0xFF6E778C)

private val EngineNames = listOf("Grain", "Stutter", "Raw", "Lattice", "Multi")
private val EngineLetters = listOf("G", "S", "R", "L")

@Composable
fun SequencerScreen(native: SeqNative, status: String, onStatus: (String) -> Unit, onLoadWav: () -> Unit) {
    var pattern by remember { mutableStateOf(IntArray(130)) }
    var peak by remember { mutableFloatStateOf(0f) }
    var grains by remember { mutableIntStateOf(0) }
    var mode by remember { mutableStateOf("slice") }
    var playing by remember { mutableStateOf(false) }
    var sliceCount by remember { mutableIntStateOf(16) }
    var engine by remember { mutableIntStateOf(0) }

    // Settings, shown with their current values
    var bpm by remember { mutableFloatStateOf(180f) }
    var density by remember { mutableFloatStateOf(0.6f) }
    var grainMs by remember { mutableFloatStateOf(90f) }
    var chaos by remember { mutableFloatStateOf(0.3f) }
    var ghost by remember { mutableFloatStateOf(0.2f) }
    var revProb by remember { mutableFloatStateOf(0.08f) }
    var pitch by remember { mutableFloatStateOf(0f) }
    var cascade by remember { mutableFloatStateOf(0f) }
    var escalate by remember { mutableFloatStateOf(0f) }
    var selfFeed by remember { mutableFloatStateOf(0.2f) }
    var stitch by remember { mutableFloatStateOf(64f) }
    var latticeK by remember { mutableFloatStateOf(4f) }
    var gain by remember { mutableFloatStateOf(0.8f) }
    var crush by remember { mutableFloatStateOf(0f) }
    var drive by remember { mutableFloatStateOf(1f) }
    var roundPeaks by remember { mutableStateOf(false) }
    var limiter by remember { mutableStateOf(true) }

    // Poll the native state for the grid, step highlight and meters
    LaunchedEffect(Unit) {
        // Send every screen default to the engine once, so the sound matches the sliders
        native.setParam(0, bpm); native.setParam(1, grainMs); native.setParam(2, chaos)
        native.setParam(3, ghost); native.setParam(4, revProb); native.setParam(5, pitch)
        native.setParam(6, cascade); native.setParam(7, escalate); native.setParam(8, selfFeed)
        native.setParam(9, stitch); native.setParam(10, latticeK); native.setParam(11, gain)
        native.setParam(12, crush); native.setParam(13, drive)
        native.setParam(14, if (roundPeaks) 1f else 0f); native.setParam(15, if (limiter) 1f else 0f)
        native.setParam(16, engine.toFloat())
        native.setEqualSlices(sliceCount)
        val state = FloatArray(3)
        while (true) {
            val buf = IntArray(130)
            native.getPattern(buf)
            pattern = buf
            native.pollState(state)
            peak = state[0]
            grains = state[2].toInt()
            delay(120L)
        }
    }

    fun push(key: Int, value: Float) = native.setParam(key, value)

    fun applyNewBreak() {
        native.generate(density)
    }

    fun tap(step: Int) {
        val slice = pattern[step]
        val rat = pattern[32 + step]
        val rev = pattern[64 + step]
        val eng = pattern[96 + step]
        var newSlice = slice
        var newRat = rat
        var newRev = rev
        var newEng = eng
        when (mode) {
            "slice" -> newSlice = if (slice + 1 >= sliceCount) -1 else slice + 1
            "rat" -> {
                val rats = intArrayOf(1, 2, 4, 8, 16, 32)
                val i = rats.indexOf(rat).coerceAtLeast(0)
                newRat = rats[(i + 1) % rats.size]
            }
            "rev" -> newRev = if (rev == 0) 1 else 0
            "eng" -> newEng = (eng + 1) % 4
        }
        native.setStep(step, newSlice, newRat, newRev, 1f, newEng)
    }

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .verticalScroll(rememberScrollState())
            .padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)
    ) {
        Text("BREAKCORE SEQ", color = Cyan, fontFamily = FontFamily.Monospace, fontWeight = FontWeight.Bold, fontSize = 16.sp)
        Text(status, color = Dim, fontSize = 12.sp)

        Panel(title = "Transport") {
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                Button(onClick = {
                    if (playing) {
                        native.stopSeq(); playing = false; onStatus("stopped")
                    } else {
                        playing = native.startSeq(); onStatus(if (playing) "running" else "audio failed to start")
                    }
                }) { Text(if (playing) "Stop" else "Start") }
                Button(
                    onClick = {
                        bpm = 196f; density = 0.75f; chaos = 0.4f; grainMs = 90f; crush = 0.2f; drive = 2.2f
                        push(0, bpm); push(2, chaos); push(1, grainMs); push(12, crush); push(13, drive)
                        applyNewBreak()
                        onStatus("hectic")
                    },
                    colors = ButtonDefaults.buttonColors(containerColor = Crimson)
                ) { Text("HECTIC") }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                OutlinedButton(onClick = { applyNewBreak() }) { Text("New break") }
                OutlinedButton(onClick = { native.mutate(0.2f) }) { Text("Mutate") }
                OutlinedButton(onClick = { native.fill() }) { Text("Fill") }
                OutlinedButton(onClick = { native.applyRules(); engine = 4; push(16, 4f) }) { Text("Rules") }
                OutlinedButton(onClick = { native.clearPattern() }) { Text("Clear") }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                OutlinedButton(onClick = {
                    native.loadSynthBreak(); native.setEqualSlices(sliceCount); onStatus("synth break loaded")
                }) { Text("Synth break") }
                OutlinedButton(onClick = onLoadWav) { Text("Load WAV") }
                OutlinedButton(onClick = {
                    val n = native.onsetCut(32)
                    sliceCount = n
                    onStatus("onset cut: $n slices")
                }) { Text("Onset cut") }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf(8, 16, 32).forEach { n ->
                    OutlinedButton(onClick = {
                        sliceCount = n
                        native.setEqualSlices(n)
                    }) { Text("$n") }
                }
                Text("slices: $sliceCount", color = Dim, fontSize = 12.sp, modifier = Modifier.padding(top = 10.dp))
            }
        }

        Panel(title = "Pattern") {
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf("slice" to "SLICE", "rat" to "RATCHET", "rev" to "REVERSE", "eng" to "ENGINE").forEach { (key, label) ->
                    Button(
                        onClick = { mode = key },
                        colors = ButtonDefaults.buttonColors(
                            containerColor = if (mode == key) Cyan else PanelBg,
                            contentColor = if (mode == key) Color.Black else Color.White
                        )
                    ) { Text(label, fontSize = 11.sp) }
                }
            }
            val len = pattern[128].coerceIn(4, 32)
            val rows = (len + 7) / 8
            for (r in 0 until rows) {
                Row(horizontalArrangement = Arrangement.spacedBy(5.dp)) {
                    for (c in 0 until 8) {
                        val s = r * 8 + c
                        if (s < len) StepCell(
                            slice = pattern[s],
                            rat = pattern[32 + s],
                            rev = pattern[64 + s],
                            eng = pattern[96 + s],
                            active = s == pattern[129],
                            showEngine = engine == 4,
                            modifier = Modifier.weight(1f),
                            onTap = { tap(s) }
                        )
                    }
                }
            }
            Text(
                "playing step ${pattern[129] + 1}/$len · grains $grains · peak ${"%.2f".format(peak)}",
                color = Dim, fontSize = 11.sp
            )
        }

        Panel(title = "Engine") {
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                EngineNames.forEachIndexed { i, name ->
                    Button(
                        onClick = { engine = i; push(16, i.toFloat()) },
                        colors = ButtonDefaults.buttonColors(
                            containerColor = if (engine == i) Cyan else PanelBg,
                            contentColor = if (engine == i) Color.Black else Color.White
                        )
                    ) { Text(name, fontSize = 11.sp) }
                }
            }
            Slider3("Lattice K", latticeK, 2f..8f) { latticeK = it; push(10, it) }
            Slider3("Stitch", stitch, 0f..512f) { stitch = it; push(9, it) }
        }

        Panel(title = "Clock and grains") {
            Slider3("BPM", bpm, 120f..220f) { bpm = it; push(0, it) }
            Slider3("Density", density, 0f..1f) { density = it }
            Slider3("Chaos", chaos, 0f..1f) { chaos = it; push(2, it) }
            Slider3("Ghosts", ghost, 0f..1f) { ghost = it; push(3, it) }
            Slider3("Grain ms", grainMs, 8f..200f) { grainMs = it; push(1, it) }
            Slider3("Reverse %", revProb, 0f..0.5f) { revProb = it; push(4, it) }
            Slider3("Pitch jitter", pitch, 0f..12f) { pitch = it; push(5, it) }
        }

        Panel(title = "Destruction") {
            Slider3("Gain", gain, 0f..1.2f) { gain = it; push(11, it) }
            Slider3("Crush", crush, 0f..1f) { crush = it; push(12, it) }
            Slider3("Drive", drive, 1f..8f) { drive = it; push(13, it) }
            Slider3("Cascade st", cascade, 0f..3f) { cascade = it; push(6, it) }
            Slider3("Escalate", escalate, 0f..1f) { escalate = it; push(7, it) }
            Slider3("Self-feed", selfFeed, 0f..1f) { selfFeed = it; push(8, it) }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Round peaks", color = Dim, modifier = Modifier.weight(1f))
                Switch(checked = roundPeaks, onCheckedChange = { roundPeaks = it; push(14, if (it) 1f else 0f) })
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Limiter", color = Dim, modifier = Modifier.weight(1f))
                Switch(checked = limiter, onCheckedChange = { limiter = it; push(15, if (it) 1f else 0f) })
            }
        }
    }
}

@Composable
private fun Panel(title: String, content: @Composable () -> Unit) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .background(PanelBg, androidx.compose.foundation.shape.RoundedCornerShape(10.dp))
            .border(1.dp, Line, androidx.compose.foundation.shape.RoundedCornerShape(10.dp))
            .padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        Text(title.uppercase(), color = Dim, fontSize = 11.sp, fontFamily = FontFamily.Monospace)
        content()
    }
}

@Composable
private fun Slider3(label: String, value: Float, range: ClosedFloatingPointRange<Float>, onChange: (Float) -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(label, color = Dim, fontSize = 12.sp, modifier = Modifier.width(60.dp))
        Slider(value = value, onValueChange = onChange, valueRange = range, modifier = Modifier.weight(1f))
        Text("%.2f".format(value), color = Color.White, fontSize = 12.sp, modifier = Modifier.width(44.dp))
    }
}

@Composable
private fun StepCell(
    slice: Int,
    rat: Int,
    rev: Int,
    eng: Int,
    active: Boolean,
    showEngine: Boolean,
    modifier: Modifier,
    onTap: () -> Unit
) {
    val on = slice >= 0
    Box(
        modifier = modifier
            .height(52.dp)
            .background(if (active && on) Color(0xFF0C2A29) else CellBg, androidx.compose.foundation.shape.RoundedCornerShape(7.dp))
            .border(1.dp, if (active) Cyan else Line, androidx.compose.foundation.shape.RoundedCornerShape(7.dp))
            .clickable { onTap() },
        contentAlignment = Alignment.Center
    ) {
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            Text(
                if (on) slice.toString(16).uppercase() else "·",
                color = if (on) Cyan else Dim,
                fontFamily = FontFamily.Monospace,
                fontWeight = FontWeight.Bold,
                fontSize = 15.sp
            )
            val tags = buildString {
                if (showEngine) append(EngineLetters[eng.coerceIn(0, 3)]).append(' ')
                if (rat > 1) append("x").append(rat).append(' ')
                if (rev == 1) append("<")
            }
            Text(tags.trim(), color = Color(0xFFFFB703), fontSize = 9.sp, fontFamily = FontFamily.Monospace)
        }
    }
}
