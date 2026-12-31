#pragma once
#include <vector>
// PLACEHOLDER: replace with your synth74 type. This one is one second of silence,
// so the first build compiles and runs without it.
inline struct { std::vector<float> monoSamples; } synth74 = {std::vector<float>(48000, 0.0f)};
