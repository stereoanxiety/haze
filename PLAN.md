# Haze by Stereo Anxiety — Development Plan

## Overview

Haze is a single-knob resonant filter VST3/AU/Standalone plugin. One macro **Cutoff**
knob sweeps a multi-stage Chamberlin state-variable filter with analog-modeled
saturation and a 4-mode **Resonance** toggle. JUCE 8 + CMake, targeting macOS (Apple Silicon +
Intel) and Windows.

The DSP is Haze's own — no other product's code or coefficients are used.
See `Source/DSP/HazeDriver.h`.

---

## Signal Flow

```
INPUT
  ├─ Input VU meter (peak hold, -48..0 dB)
  ├─ Input gain (-12 dB fixed)
  ├─ Coefficient smoothing (one-pole slew, 10ms TC — no zipper noise)
  ├─ Multi-stage SVF low-pass filter
  │   1/2/4 stages (selectable: 6/12/24 dB/oct)
  │   Per-stage soft clip (analog saturation model)
  ├─ Multi-band THD EQ (sub 125 Hz +22 dB, low 250 Hz 0 dB, hf 8878 Hz +7 dB)
  ├─ Final voicing shelf (10 kHz +3 dB)
  ├─ Output soft clipper (-12 dB threshold)
  ├─ TPDF dither (-90 dB noise floor)
  ├─ Output VU meter (peak hold, -32..0 dB)
  └─ Bypass
OUTPUT
```

---

## Status snapshot

| Phase | State |
|-------|-------|
| 0 — Scaffold (CMake/JUCE, VST3/AU/Standalone, tests, CI) | ✅ done |
| 1 — Filter engine (`HazeDriver`, own voicing) | ✅ done (see fixes below) |
| 2 — GUI / visual identity (Cutoff + Resonance, Haze palette) | ✅ done |
| 3 — Features (mix, presets) | ▢ |
| 4 — Polish & validation | ◐ tests 437/437 + pluginval str-8 PASS |
| 5 — Distribution | ▢ |

---

## Phase 0 — Scaffold ▢

- [ ] CMakeLists.txt (mirror Dust structure with `Haze` target)
- [ ] Source/PluginProcessor.h/.cpp (JUCE AudioProcessor)
- [ ] Source/PluginEditor.h/.cpp (JUCE AudioProcessorEditor)
- [ ] Source/HazeLookAndFeel.h (custom LookAndFeel)
- [ ] Resources/ assets (background, knob, button, logo, fonts)
- [ ] Tests/test_main.cpp (CTest integration)
- [ ] pluginval CI

---

## Phase 1 — Filter Engine ✅ DONE

- [x] Parameter mapping
- [x] Chamberlin SVF topology
- [x] Per-stage soft clipping
- [x] Multi-band EQ post-filter
- [x] TPDF dither
- [x] Coefficient smoothing for zipper-free modulation
- [x] 4 resonance modes
- [x] Selectable filter order (6/12/24 dB/oct)
- [x] Original voicing (own coefficients, tuned independently)

### Engine fixes during scaffolding (the original `HazeDriver` emitted NaN on default settings)
- [x] Post-EQ biquads: corrected flipped denominator (`a1`/`a2`) signs — the RBJ
      coefficients were stored negated relative to `BQ::process`'s positive-`a` transposed
      DF2 form, so every sample diverged regardless of filter settings.
- [x] Filter topology: replaced the conditionally-stable Chamberlin SVF (unstable as cutoff
      approached Nyquist, incl. the default fully-open position) with a TPT/trapezoidal SVF
      (Simper/Zavalishin), `g = tan(pi*fc/fs)` — unconditionally stable to Nyquist, full
      cutoff range preserved.
- [x] Resonance ladder: was inverted and overdamped (Off=0.707 then *decreasing* 0.49/0.16/0.06).
      Now increasing: Off≈0.707, Low≈1.5, Mid≈4, High≈8.

---

## Parameters

### User-facing (GUI)
| Parameter | Range | Default | Unit |
|-----------|-------|---------|------|
| Cutoff | 0.0 – 10.0 | 10.0 | — |
| Resonance Mode | Off / Low / Mid / High | Low | — |

### Host-automatable (hidden)
| Parameter | Range | Default | Purpose |
|-----------|-------|---------|---------|
| Filter Order | 6/12/24 dB | 12 dB | Slope steepness |
| Time Constant | 0.1–1000 ms | 10 ms | Zipper-free smoothing |
| Input Gain | -60..+6 dB | -12 dB | Pre-filter gain |
| THD Drive | -100..0 dB | -20 dB | Saturation intensity |
| Clipper Threshold | -60..+6 dB | 0 dB | Soft-clip knee |
| Clipper Order | 0–11 | 5 | Soft-clip hardness |
| Sub EQ Freq | 1–1000 Hz | 125 Hz | Sub-band center |
| Sub EQ Gain | -24..+24 dB | +22.3 dB | Sub-band boost |
| Low EQ Freq | 50–250 Hz | 250 Hz | Low-band center |
| Low EQ Gain | -24..+24 dB | 0 dB | Low-band gain |
| HF EQ Freq | 1000–30000 Hz | 8878 Hz | High-band center |
| HF EQ Gain | -24..+24 dB | +7.1 dB | Air/shimmer |
| Asymmetry Gain | -0.5..+0.5 | 0 | Even harmonic color |
| Dither Level | -140..0 dB | -90 dB | Dither amplitude |
| Output Clip Thr | -60..+6 dB | -12 dB | Output ceiling |

### Metering (display only)
| Parameter | Range | Purpose |
|-----------|-------|---------|
| In VU L/R | -48..0 dB | Input level |
| Out VU L/R | -32..0 dB | Output level |

---

## License Note

Haze is an original implementation that uses no borrowed code, coefficients, or
binaries.
