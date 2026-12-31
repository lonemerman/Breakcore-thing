package com.example.breakcore6d.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.*
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay
import kotlin.math.*

// Palette Constants
private val BgChassis     = Color(0xFF07080B)
private val PanelSurface  = Color(0xFF0F1117)
private val PanelBorder   = Color(0xFF1F2433)
private val AcidCyan      = Color(0xFF00F5D4)
private val SnareAmber    = Color(0xFFFFB703)
private val GlitchCrimson = Color(0xFFFF0055)
private val MutedSlate    = Color(0xFF6E778C)

data class VsnaresTelemetry(
    val x: Float = 0f, val y: Float = 0f, val z: Float = 1f,
    val vx: Float = 0f, val vy: Float = 0f, val vz: Float = 0f,
    val activeSlice: Int = 0, val totalSlices: Int = 14,
    val ratchetDivisor: Int = 1, val playheadNorm: Float = 0f,
    val playbackSpeed: Float = 1f, val ringModMix: Float = 0f,
    val crushAmount: Float = 0f, val currentStep: Int = 0,
    val stepsPerBar: Int = 14, val oddAccent: Boolean = false,
    val offset09xx: Boolean = false
)

// Telemetry slot layout (16 floats). Matches BreakResampler::packTelemetry on the native side.
// Flag bit 1 is the ghost-jump trigger. The Kotlin field name offset09xx is kept for the tracker.

@Composable
fun Breakcore6DPerformanceScreen(
    waveformPeaks: FloatArray,
    sliceStartNorms: FloatArray,
    bpm: Float,
    onBpmChange: (Float) -> Unit,
    pollTelemetry: (FloatArray) -> Unit,
    onManualVectorTouch: (mx: Float, my: Float, mz: Float, dt: Float) -> Unit,
    onToggleChaosMode: (Boolean) -> Unit,
    onToggleSynth: (Boolean) -> Unit,
    onCycleMeter: (Int) -> Unit,
    onLoadWavClick: () -> Unit,
    onExportBounceClick: () -> Unit,
    statusMessage: String,
    modifier: Modifier = Modifier
) {
    var telemetry by remember { mutableStateOf(VsnaresTelemetry()) }
    var chaosMode by remember { mutableStateOf(false) }
    var synthEnabled by remember { mutableStateOf(true) }
    var meterIdx by remember { mutableIntStateOf(0) }
    val meterLabels = listOf("7/4", "5/4", "11/8", "4/4")

    // 6D Trajectory Trail Ring Buffer
    val trailCapacity = 56
    val trailX = remember { FloatArray(trailCapacity) }
    val trailY = remember { FloatArray(trailCapacity) }
    val trailZ = remember { FloatArray(trailCapacity) }
    val trailKin = remember { FloatArray(trailCapacity) }
    var trailHead by remember { mutableIntStateOf(0) }

    // Live Renoise Tracker Hex Log (4 visible rows)
    val trackerHistory = remember { mutableStateListOf("00 | C-4 01 .. 0900", "01 | --- .. .. 0000", "02 | D#4 01 40 0R04", "03 | --- .. .. 0B00") }
    var lastLoggedStep by remember { mutableIntStateOf(-1) }

    // Pad state (touch vector in [-1, 1]), z comes from a slider
    var padX by remember { mutableFloatStateOf(0f) }
    var padY by remember { mutableFloatStateOf(0f) }
    var padZ by remember { mutableFloatStateOf(0.5f) }
    var padSize by remember { mutableStateOf(IntSize(1, 1)) }
    var padDecaying by remember { mutableStateOf(false) }
    var lastTouchNanos by remember { mutableLongStateOf(System.nanoTime()) }

    LaunchedEffect(Unit) {
        val rawBuffer = FloatArray(16)
        while (true) {
            pollTelemetry(rawBuffer)
            val flags = rawBuffer[15].toInt()
            val t = VsnaresTelemetry(
                x = rawBuffer[0], y = rawBuffer[1], z = rawBuffer[2],
                vx = rawBuffer[3], vy = rawBuffer[4], vz = rawBuffer[5],
                activeSlice = rawBuffer[6].toInt(),
                totalSlices = rawBuffer[7].toInt().coerceAtLeast(1),
                ratchetDivisor = rawBuffer[8].toInt().coerceAtLeast(1),
                playheadNorm = rawBuffer[9].coerceIn(0f, 1f),
                playbackSpeed = rawBuffer[10],
                ringModMix = rawBuffer[11],
                crushAmount = rawBuffer[12],
                currentStep = rawBuffer[13].toInt().coerceAtLeast(0),
                stepsPerBar = rawBuffer[14].toInt().coerceIn(4, 16),
                oddAccent = (flags and 1) != 0,
                offset09xx = (flags and 2) != 0
            )
            telemetry = t

            trailX[trailHead] = t.x
            trailY[trailHead] = t.y
            trailZ[trailHead] = t.z
            trailKin[trailHead] = hypot(hypot(t.vx, t.vy), t.vz)
            trailHead = (trailHead + 1) % trailCapacity

            // Update Renoise Tracker Hex Display on step transitions
            if (t.currentStep != lastLoggedStep) {
                lastLoggedStep = t.currentStep
                val stepHex = t.currentStep.toString(16).uppercase().padStart(2, '0')
                val sliceHex = t.activeSlice.toString(16).uppercase().padStart(2, '0')
                val fxCmd = when {
                    t.playbackSpeed < 0f -> "0B00"
                    t.ratchetDivisor > 1 -> "0R${t.ratchetDivisor.toString(16).uppercase().padStart(2, '0')}"
                    t.offset09xx         -> "0940"
                    t.ringModMix > 0.25f -> "0E${(t.ringModMix * 15).toInt().toString(16).uppercase()}0"
                    else                 -> "0000"
                }
                val noteNames = arrayOf("C-4", "D-4", "D#4", "F#4", "G-4", "G#4", "B-4")
                val noteStr = noteNames[t.activeSlice % noteNames.size]
                trackerHistory.removeAt(0)
                trackerHistory.add("$stepHex | $noteStr $sliceHex $fxCmd")
            }
            delay(16L)
        }
    }

    // Release decay: the pad position falls back to centre exponentially
    LaunchedEffect(padDecaying) {
        if (!padDecaying) return@LaunchedEffect
        while (abs(padX) + abs(padY) > 0.002f) {
            padX *= 0.9f
            padY *= 0.9f
            val now = System.nanoTime()
            val dt = ((now - lastTouchNanos) / 1e9f).coerceIn(0.001f, 0.1f)
            lastTouchNanos = now
            onManualVectorTouch(padX, padY, padZ, dt)
            delay(16L)
        }
        padX = 0f
        padY = 0f
        onManualVectorTouch(0f, 0f, padZ, 0.016f)
        padDecaying = false
    }

    Column(
        modifier = modifier
            .fillMaxSize()
            .background(BgChassis)
            .padding(10.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        // =====================================================================
        // MODULE 1: TOP CONSOLE HEADER + RENOISE HEX TICKER
        // =====================================================================
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .background(PanelSurface, RoundedCornerShape(6.dp))
                .border(1.dp, PanelBorder, RoundedCornerShape(6.dp))
                .padding(8.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Column(modifier = Modifier.weight(1.1f)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(
                        text = "V.SNARES 6D",
                        color = AcidCyan,
                        fontFamily = FontFamily.Monospace,
                        fontWeight = FontWeight.ExtraBold,
                        fontSize = 15.sp
                    )
                    // Interactive Time-Signature Selector Pill
                    Box(
                        modifier = Modifier
                            .background(AcidCyan.copy(alpha = 0.16f), RoundedCornerShape(4.dp))
                            .border(1.dp, AcidCyan, RoundedCornerShape(4.dp))
                            .clickable {
                                meterIdx = (meterIdx + 1) % 4
                                onCycleMeter(meterIdx)
                            }
                            .padding(horizontal = 8.dp, vertical = 2.dp)
                    ) {
                        Text(
                            text = meterLabels[meterIdx],
                            color = AcidCyan,
                            fontFamily = FontFamily.Monospace,
                            fontWeight = FontWeight.Bold,
                            fontSize = 11.sp
                        )
                    }
                }
                Spacer(modifier = Modifier.height(3.dp))
                Text(
                    text = statusMessage,
                    color = MutedSlate,
                    fontFamily = FontFamily.Monospace,
                    fontSize = 9.sp,
                    maxLines = 1
                )
            }

            // Mini Scrolling Renoise Tracker Pattern Column
            Column(
                modifier = Modifier
                    .background(Color(0xFF08090D), RoundedCornerShape(4.dp))
                    .border(1.dp, Color(0xFF1A1E2B), RoundedCornerShape(4.dp))
                    .padding(horizontal = 8.dp, vertical = 4.dp),
                horizontalAlignment = Alignment.End
            ) {
                trackerHistory.forEachIndexed { idx, rowText ->
                    val isCurrentRow = (idx == trackerHistory.lastIndex)
                    Text(
                        text = rowText,
                        color = if (isCurrentRow) SnareAmber else MutedSlate.copy(alpha = 0.55f),
                        fontFamily = FontFamily.Monospace,
                        fontWeight = if (isCurrentRow) FontWeight.Bold else FontWeight.Normal,
                        fontSize = 9.sp,
                        lineHeight = 11.sp
                    )
                }
            }
        }

        // =====================================================================
        // MODULE 2: ODD-METER COMPOUND STEP SEQUENCER STRIP
        // =====================================================================
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .height(14.dp),
            horizontalArrangement = Arrangement.spacedBy(3.dp)
        ) {
            val steps = telemetry.stepsPerBar
            for (step in 0 until steps) {
                val isGroupAccent = when (steps) {
                    14 -> (step == 0 || step == 6 || step == 10) // 7/4 [3+2+2]
                    else -> step % 4 == 0
                }
                val isActive = step == telemetry.currentStep
                Box(
                    modifier = Modifier
                        .weight(1f)
                        .fillMaxHeight()
                        .background(
                            when {
                                isActive -> AcidCyan
                                isGroupAccent -> SnareAmber.copy(alpha = 0.6f)
                                else -> PanelBorder
                            },
                            RoundedCornerShape(2.dp)
                        )
                )
            }
        }

        // =====================================================================
        // MODULE 3: 6D TRAJECTORY (x/y plane, trail colour = kinetic energy)
        // =====================================================================
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .weight(1f)
                .background(PanelSurface, RoundedCornerShape(6.dp))
                .border(1.dp, PanelBorder, RoundedCornerShape(6.dp))
                .padding(6.dp)
        ) {
            Canvas(modifier = Modifier.fillMaxSize()) {
                val w = size.width
                val h = size.height
                drawLine(PanelBorder, Offset(0f, h / 2f), Offset(w, h / 2f), strokeWidth = 1f)
                drawLine(PanelBorder, Offset(w / 2f, 0f), Offset(w / 2f, h), strokeWidth = 1f)
                for (i in 0 until trailCapacity) {
                    val idx = (trailHead + i) % trailCapacity
                    val age = (i + 1).toFloat() / trailCapacity
                    val kin = trailKin[idx].coerceIn(0f, 1f)
                    val px = (trailX[idx] + 1f) / 2f * w
                    val py = (1f - (trailY[idx] + 1f) / 2f) * h
                    drawCircle(
                        color = lerp(MutedSlate, GlitchCrimson, kin).copy(alpha = age),
                        radius = 2.dp.toPx() + kin * 3.dp.toPx(),
                        center = Offset(px, py)
                    )
                }
            }
        }

        // =====================================================================
        // MODULE 4: WAVEFORM + SLICE GRID + PLAYHEAD
        // =====================================================================
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(90.dp)
                .background(PanelSurface, RoundedCornerShape(6.dp))
                .border(1.dp, PanelBorder, RoundedCornerShape(6.dp))
                .padding(6.dp)
        ) {
            Canvas(modifier = Modifier.fillMaxSize()) {
                val w = size.width
                val h = size.height
                val n = waveformPeaks.size
                if (n > 0) {
                    val barW = w / n
                    for (i in 0 until n) {
                        val amp = waveformPeaks[i].coerceIn(0f, 1f) * (h / 2f)
                        drawLine(
                            color = MutedSlate,
                            start = Offset(i * barW + barW / 2f, h / 2f - amp),
                            end = Offset(i * barW + barW / 2f, h / 2f + amp),
                            strokeWidth = max(1f, barW * 0.8f)
                        )
                    }
                }
                for (s in sliceStartNorms) {
                    val x = s.coerceIn(0f, 1f) * w
                    drawLine(PanelBorder, Offset(x, 0f), Offset(x, h), strokeWidth = 1f)
                }
                // Playhead: equal-width slices, so the global position is (slice + inner) / total
                val total = telemetry.totalSlices.coerceAtLeast(1)
                val head = ((telemetry.activeSlice + telemetry.playheadNorm) / total).coerceIn(0f, 1f) * w
                drawLine(AcidCyan, Offset(head, 0f), Offset(head, h), strokeWidth = 2f)
            }
        }

        // =====================================================================
        // MODULE 5: 6D READOUT
        // =====================================================================
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceEvenly
        ) {
            listOf(
                "x" to telemetry.x, "y" to telemetry.y, "z" to telemetry.z,
                "vx" to telemetry.vx, "vy" to telemetry.vy, "vz" to telemetry.vz
            ).forEach { (label, value) ->
                Text(
                    text = "$label ${"%+.2f".format(value)}",
                    color = if (label.startsWith("v")) GlitchCrimson else AcidCyan,
                    fontFamily = FontFamily.Monospace,
                    fontSize = 10.sp
                )
            }
        }

        // =====================================================================
        // MODULE 6: TOUCH PAD + CONTROLS
        // =====================================================================
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Box(
                modifier = Modifier
                    .weight(1f)
                    .aspectRatio(1f)
                    .onSizeChanged { padSize = it }
                    .background(Color(0xFF0A0C12), RoundedCornerShape(8.dp))
                    .border(1.dp, PanelBorder, RoundedCornerShape(8.dp))
                    .pointerInput(Unit) {
                        fun updatePad(pos: Offset) {
                            val nx = (pos.x / padSize.width.coerceAtLeast(1)) * 2f - 1f
                            val ny = 1f - (pos.y / padSize.height.coerceAtLeast(1)) * 2f
                            padX = nx.coerceIn(-1f, 1f)
                            padY = ny.coerceIn(-1f, 1f)
                            val now = System.nanoTime()
                            val dt = ((now - lastTouchNanos) / 1e9f).coerceIn(0.001f, 0.1f)
                            lastTouchNanos = now
                            onManualVectorTouch(padX, padY, padZ, dt)
                        }
                        detectDragGestures(
                            onDragStart = { pos -> padDecaying = false; updatePad(pos) },
                            onDrag = { change, _ -> change.consume(); updatePad(change.position) },
                            onDragEnd = { padDecaying = true },
                            onDragCancel = { padDecaying = true }
                        )
                    }
            ) {
                Canvas(modifier = Modifier.fillMaxSize()) {
                    drawCircle(
                        color = AcidCyan,
                        radius = 9.dp.toPx(),
                        center = Offset((padX + 1f) / 2f * size.width, (1f - (padY + 1f) / 2f) * size.height)
                    )
                }
            }

            Column(
                modifier = Modifier.weight(1f),
                verticalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                Text("Z axis ${"%+.2f".format(padZ)}", color = MutedSlate, fontFamily = FontFamily.Monospace, fontSize = 10.sp)
                Slider(
                    value = padZ,
                    onValueChange = { padZ = it; onManualVectorTouch(padX, padY, padZ, 0.016f) },
                    valueRange = -1f..1f
                )
                Text("BPM ${bpm.toInt()}", color = MutedSlate, fontFamily = FontFamily.Monospace, fontSize = 10.sp)
                Slider(
                    value = bpm,
                    onValueChange = onBpmChange,
                    valueRange = 80f..200f
                )
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    PerfToggle("CHAOS", chaosMode) {
                        chaosMode = !chaosMode
                        onToggleChaosMode(chaosMode)
                    }
                    PerfToggle("SYNTH", synthEnabled) {
                        synthEnabled = !synthEnabled
                        onToggleSynth(synthEnabled)
                    }
                }
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    PerfToggle("LOAD WAV", false, onLoadWavClick)
                    PerfToggle("EXPORT", false, onExportBounceClick)
                }
            }
        }
    }
}

// Compact toggle/button used by the control panel.
@Composable
private fun PerfToggle(label: String, active: Boolean, onClick: () -> Unit) {
    Box(
        modifier = Modifier
            .background(
                if (active) GlitchCrimson.copy(alpha = 0.25f) else PanelSurface,
                RoundedCornerShape(4.dp)
            )
            .border(1.dp, if (active) GlitchCrimson else PanelBorder, RoundedCornerShape(4.dp))
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 6.dp)
    ) {
        Text(
            text = label,
            color = if (active) GlitchCrimson else MutedSlate,
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.Bold,
            fontSize = 11.sp
        )
    }
}
