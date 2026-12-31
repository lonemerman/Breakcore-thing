package com.example.breakcore6d

// JNI bridge for the sequencer (seq_jni.cpp). Native names are tied to this class:
// Java_com_example_breakcore6d_SeqNative_<method>. Keep it a class, not an object.
//
// Pattern layout from getPattern (130 ints):
//   [0..31] slice (-1 off)   [32..63] ratchet   [64..95] reverse (0/1)
//   [96..127] engine (0 grain, 1 stutter, 2 raw, 3 lattice)   [128] length   [129] current step
//
// Settings keys for setParam:
//   0 bpm  1 grainMs  2 chaos  3 ghost  4 revProb  5 pitchRange  6 cascade  7 escalate
//   8 selfFeed  9 stitchLen  10 latticeK  11 gain  12 crush  13 drive
//   14 roundPeaks (0/1)  15 limiter (0/1)  16 engine (0 grain, 1 stutter, 2 raw, 3 lattice, 4 multi)
class SeqNative {

    companion object {
        init {
            System.loadLibrary("breakcore6d")
        }
    }

    external fun startSeq(): Boolean
    external fun stopSeq()
    external fun loadSynthBreak()
    external fun loadWavBytes(wavBytes: ByteArray): Boolean
    external fun setEqualSlices(count: Int)
    external fun onsetCut(maxSlices: Int): Int
    external fun generate(density: Float)
    external fun applyRules()
    external fun mutate(amount: Float)
    external fun fill()
    external fun clearPattern()
    external fun setStep(step: Int, slice: Int, rat: Int, rev: Int, prob: Float, eng: Int)
    external fun setLength(len: Int)
    external fun getPattern(out: IntArray)
    external fun setParam(key: Int, value: Float)
    external fun pollState(out: FloatArray)
}
