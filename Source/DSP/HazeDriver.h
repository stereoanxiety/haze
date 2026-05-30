#pragma once

#include <cmath>
#include <algorithm>
#include <cstring>

// =============================================================================
// HazeDriver — Haze's single-knob resonant filter (original DSP).
//
// Signal flow (per sample, one channel):
//   m = input * inGain
//   for stage in 0..N:                              // N cascaded DF1 biquads
//       m = biquad(m)                               // resonant low-pass
//       m = softClip(m, stageThr, order)            // x*(t^N/(|x|^N+t^N))^(1/N)
//   y   = eqShape(m)                                // parallel harmonic pre-shape
//   thd = thdMix * y * asymSaturate(y)              // asymmetric rational waveshaper
//   pre = m + thd                                   // parallel mix
//   out = softClip(pre, outThr, order) * outGain
//   out += tpdf() * ditherLin;  if (bypass) out = input
//
// The main resonant LPF uses standard RBJ biquad coefficients (bilinear-transformed
// analog low-pass) driven by an exponential cutoff map and a 4-step Q ladder.
// =============================================================================
class HazeDriver
{
public:
    static constexpr double kPi = 3.14159265358979323846;

    enum ResonanceMode { kOff = 0, kLow = 1, kMid = 2, kHigh = 3 };
    enum FilterOrder   { k6dB = 0, k12dB = 1, k24dB = 2 };

    void setSampleRate (double sr)
    {
        sampleRate = (sr > 0.0) ? sr : 44100.0;
        designSmoothing();
        designEqShelves();
        designFilter();
    }

    void reset()
    {
        for (int i = 0; i < kMaxStages; ++i) bq[i] = MainBiquad{};
        eqLo = eqHi = ShelfState{};
        ditherZ1 = ditherZ2 = 0.0;
        inPeak = outPeak = 0.0;
        // snap smoothed coefficients to their targets (no startup ramp)
        sb0 = tb0; sb1 = tb1; sb2 = tb2; sa1 = ta1; sa2 = ta2;
    }

    // ---- cutoff mapping: knob 0..10 -> 15.625 .. 21357.44 Hz (exponential) ----
    void setKnob (double k)
    {
        knob = std::clamp (k, 0.0, 10.0);
        designFilter();
    }

    void setResonanceMode (int mode)
    {
        resonanceMode = std::clamp (mode, 0, 3);
        designFilter();
    }

    void setFilterOrder (int order)
    {
        filterOrder = std::clamp (order, 0, 2);
    }

    void setBypass (bool b) { bypassActive = b; }

    // ============================================================
    //  per-sample processing (mono)
    // ============================================================
    float processSample (float input)
    {
        const double in = (double) input;

        // --- input peak hold ---
        const double ain = std::fabs (in);
        if (ain > inPeak) inPeak = ain;

        // --- coefficient smoothing (one-pole, ~10 ms) — zipper-free sweeps ---
        sb0 += tc * (tb0 - sb0);
        sb1 += tc * (tb1 - sb1);
        sb2 += tc * (tb2 - sb2);
        sa1 += tc * (ta1 - sa1);
        sa2 += tc * (ta2 - sa2);

        // --- input gain ---
        double m = in * inGainLin;

        // --- main resonant LPF: N cascaded DF1 biquads + per-stage soft clip ---
        const int stages = activeStages();
        for (int i = 0; i < stages; ++i)
        {
            m = bq[i].process (m, sb0, sb1, sb2, sa1, sa2);
            m = softClip (m, kStageThreshLin, kClipOrder);   // gentle, transparent at low level
        }

        // --- parallel harmonic (THD) path: shape -> asymmetric saturate -> mix ---
        const double y   = eqShape (m);
        const double thd = kThdMix * y * asymShape (y);
        double pre = m + kThdDepth * thd;

        // --- output soft clip + makeup gain ---
        pre = softClip (pre, kOutThreshLin, kClipOrder);
        double out = pre * outGainLin;

        // --- TPDF dither ---
        out += tpdf() * ditherLin;

        // --- output peak hold ---
        const double aout = std::fabs (out);
        if (aout > outPeak) outPeak = aout;

        // --- bypass (state stays warm) ---
        if (bypassActive) out = in;

        return (float) out;
    }

    // introspection
    double currentCutoffHz() const { return cutoffHz; }
    double currentQ()        const { return filterQ; }
    double inputPeakDb()     const { return inPeak  > 0.0 ? 20.0 * std::log10 (inPeak)  : -96.0; }
    double outputPeakDb()    const { return outPeak > 0.0 ? 20.0 * std::log10 (outPeak) : -96.0; }

    void decayMeters (double rateHz, int blockSize)
    {
        const double decay = std::pow (std::exp (-1.0 / (rateHz * 0.5)), (double) blockSize);
        inPeak  *= decay;
        outPeak *= decay;
    }

private:
    // ============================================================
    //  main filter — 4-state Direct-Form-I biquad
    //  y[n] = b0 x[n] + b1 x[n-1] + b2 x[n-2] - a1 y[n-1] - a2 y[n-2]
    // ============================================================
    struct MainBiquad
    {
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
        inline double process (double x, double b0, double b1, double b2,
                               double a1, double a2)
        {
            const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = x;
            y2 = y1; y1 = y;
            return y;
        }
    };

    struct ShelfState { double x1 = 0.0, y1 = 0.0; };

    int activeStages() const
    {
        // 6/12 dB -> one 2-pole biquad; 24 dB -> two cascaded biquads.
        switch (filterOrder) { case k24dB: return 2; default: return 1; }
    }

    // ---- cutoff + resonance design ----
    void designFilter()
    {
        // knob 0..10 -> Hz: 15.625 * 2.058604495777040^knob
        cutoffHz = kFreqMin * std::pow (kFreqBase, knob);
        cutoffHz = std::min (cutoffHz, 0.49 * sampleRate);

        filterQ = resonanceModeToQ (resonanceMode);
        designRbjLowpass (cutoffHz, filterQ);
    }

    void designRbjLowpass (double fc, double Q)
    {
        const double w0 = 2.0 * kPi * fc / sampleRate;
        const double cw = std::cos (w0), sw = std::sin (w0);
        const double alpha = sw / (2.0 * std::max (Q, 1e-4));
        const double a0 = 1.0 + alpha;
        tb0 = ((1.0 - cw) * 0.5) / a0;
        tb1 = (1.0 - cw) / a0;
        tb2 = ((1.0 - cw) * 0.5) / a0;
        ta1 = (-2.0 * cw) / a0;
        ta2 = (1.0 - alpha) / a0;
    }

    static double resonanceModeToQ (int mode)
    {
        // resonance boost ladder: Off/Low/Mid/High = 0/6/12/22 dB.
        // Peak height of a 2-pole LPF ~= Q (for Q>>1), so Q = 10^(dB/20); Off = Butterworth.
        switch (mode)
        {
            case kLow:  return 1.995;   // ~ +6 dB
            case kMid:  return 3.981;   // ~ +12 dB
            case kHigh: return 12.589;  // ~ +22 dB, near self-oscillation
            case kOff:
            default:    return 0.70710678;
        }
    }

    void designSmoothing()
    {
        tc = (sampleRate > 0.0) ? (1.0 - std::exp (-1.0 / (kTcMs * 0.001 * sampleRate))) : 1.0;
    }

    // ============================================================
    //  soft clip — x * (t^N / (|x|^N + t^N))^(1/N); saturates toward +-threshold
    // ============================================================
    static double softClip (double x, double threshold, int order)
    {
        if (order <= 0 || threshold <= 0.0) return x;
        const double ax = std::fabs (x);
        double r = ax / threshold, rn = 1.0;
        for (int n = order; n > 0; n >>= 1) { if (n & 1) rn *= r; r *= r; }  // rn = (|x|/t)^N
        return x / std::pow (1.0 + rn, 1.0 / (double) order);
    }

    // ============================================================
    //  parallel THD path: gentle harmonic pre-shape + asymmetric rational saturator
    //  (pre-shape EQ kept gentle and the denominators epsilon-clamped).
    // ============================================================
    void designEqShelves()
    {
        // first-order band split: sub 125 Hz, air 8878 Hz
        eqLoCoef = std::tan (kPi * 125.0  / sampleRate);   // 1-pole LP -> sub band (125 Hz)
        eqHiCoef = std::tan (kPi * 8878.0 / sampleRate);   // 1-pole LP -> air complement (8878 Hz)
    }

    double eqShape (double m)
    {
        // THD pre-shape: emphasise the sub (125 Hz) and air (8878 Hz) bands so the
        // asymmetric shaper generates program-dependent harmonics there (250 Hz mid band
        // is a no-op). Emphasis kept unity-ish broadband so y stays small (the asym shaper
        // with c=-1 has poles at y=+-0.5).
        const double lo  = eqLo.y1 + eqLoCoef * (m - eqLo.y1);  eqLo.y1 = lo;   // LP @125 (sub)
        const double air = eqHi.y1 + eqHiCoef * (m - eqHi.y1);  eqHi.y1 = air;  // LP @8878
        const double hi  = m - air;                                            // HP >8878 (air)
        return m + kSubEmph * lo + kAirEmph * hi;
    }

    static double asymShape (double y)
    {
        // asymmetric rational waveshaper, denominators clamped away from 0
        const double c  = kAthdC;
        const double ay = std::fabs (y);
        const double dp = clampDen (c + y + ay);     // y>0: c+2y ; y<0: c
        const double dn = clampDen ((y - c) - ay);   // y>0: -c   ; y<0: 2y-c
        return kVolHigh - (kVolLow * c) / dp + (kVolMid * c) / dn;
    }

    static double clampDen (double d)
    {
        // c=-1.0 puts poles at y=+-0.5; widen the guard so a crossing stays bounded
        // (y is small in practice, so this rarely engages).
        const double e = 0.05;
        if (d >= 0.0 && d <  e) return e;
        if (d <  0.0 && d > -e) return -e;
        return d;
    }

    // ============================================================
    //  TPDF dither
    // ============================================================
    double tpdf()
    {
        const double out = ditherZ1;
        ditherZ1 = ditherZ2;
        ditherZ2 = lcg() + lcg() - 1.0;
        return out;
    }
    double lcg()
    {
        ditherSeed = ditherSeed * 1664525u + 1013904223u;
        return (double) (ditherSeed >> 9) / 8388608.0;
    }

    // ============================================================
    //  constants
    // ============================================================
    double sampleRate = 44100.0;

    // cutoff map
    static constexpr double kFreqMin  = 15.625;
    static constexpr double kFreqBase = 2.058604495777040;   // (21357.44/15.625)^0.1

    static constexpr double kTcMs = 10.0;                    // smoothing time constant (ms)

    // gain staging: drive the nonlinearity at -12 dB, make it up so output is ~unity.
    // Output makeup is +14.5 (not +12): the parallel-THD path subtracts ~2.5 dB of level
    // in the linear regime, so the extra +2.5 dB lands the open-filter passband at 0 dB.
    static constexpr double kInGainDb  = -12.0;
    static constexpr double kOutGainDb = +14.5;
    const double inGainLin  = std::pow (10.0, kInGainDb  / 20.0);   // 0.25119
    const double outGainLin = std::pow (10.0, kOutGainDb / 20.0);   // 3.98107

    // soft clip: order 5; per-stage threshold 0 dB (transparent at level), output -1 dB ceiling
    static constexpr int    kClipOrder      = 5;
    static constexpr double kStageThreshDb  = 0.0;
    static constexpr double kOutThreshDb    = -1.0;
    const double kStageThreshLin = std::pow (10.0, kStageThreshDb / 20.0);
    const double kOutThreshLin   = std::pow (10.0, kOutThreshDb   / 20.0);

    // parallel THD constants
    static constexpr double kVolLow  =  0.006830887362082;
    static constexpr double kVolMid  =  0.053187140701083;
    static constexpr double kVolHigh = -0.239385882802718;
    static constexpr double kThdMix  =  0.693029629463717;
    static constexpr double kAthdC   = -1.0;     // asym shaper constant; poles at y=+-0.5 guarded
                                                 // by clampDen + the small-y pre-shape.
    static constexpr double kSubEmph =  1.0;     // sub-band (125 Hz) emphasis into the shaper
    static constexpr double kAirEmph =  0.3;     // air-band (8878 Hz) emphasis into the shaper
    static constexpr double kThdDepth = 1.0;     // overall parallel-THD depth

    static constexpr double kDitherDb = -90.0;
    const double ditherLin = std::pow (10.0, kDitherDb / 20.0);

    // runtime state
    double knob = 10.0;
    double cutoffHz = 21357.0;
    double filterQ  = 0.70710678;
    int    resonanceMode = kLow;
    int    filterOrder   = k12dB;
    bool   bypassActive  = false;

    // main filter target + smoothed digital biquad coefficients
    double tb0 = 1.0, tb1 = 0.0, tb2 = 0.0, ta1 = 0.0, ta2 = 0.0;
    double sb0 = 1.0, sb1 = 0.0, sb2 = 0.0, sa1 = 0.0, sa2 = 0.0;
    double tc = 1.0;

    static constexpr int kMaxStages = 2;
    MainBiquad bq[kMaxStages];

    // parallel-THD pre-shape state
    ShelfState eqLo, eqHi;
    double eqLoCoef = 0.0, eqHiCoef = 0.0;

    // dither + meters
    double ditherZ1 = 0.0, ditherZ2 = 0.0;
    unsigned int ditherSeed = 0x1a2b3c4du;
    double inPeak = 0.0, outPeak = 0.0;
};
