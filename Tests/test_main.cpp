// Haze test suite — single JUCE-linked exe so one llvm-cov run covers the engine
// (HazeDriver.h), the processor (PluginProcessor.cpp) and the editor
// (PluginEditor.cpp). Zero-dependency harness (no Catch2). Tests assert real DSP
// properties (low cutoff attenuates highs, resonance modes change Q, finiteness across
// the parameter space, bypass passes dry through) plus branch reachability, rather than
// brittle golden samples.
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <JuceHeader.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>

static int g_fail = 0, g_total = 0;
#define CHECK(cond) do { ++g_total; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a,b,tol) do { ++g_total; const double _d = std::fabs((double)(a)-(double)(b)); \
    if (_d > (tol)) { ++g_fail; std::printf("FAIL %s:%d  |%g - %g| = %g > %g\n", \
    __FILE__, __LINE__, (double)(a), (double)(b), _d, (double)(tol)); } } while (0)

// =====================================================================
// HAZE FILTER ENGINE (HazeDriver — multi-stage SVF + post-EQ)
// =====================================================================

// Steady-state RMS of a sine at frequency f through the engine at a given knob position.
static double engineToneRms (double knob, double f, double amp = 0.3, double sr = 44100.0)
{
    HazeDriver e; e.setSampleRate (sr); e.setFilterOrder (HazeDriver::k12dB);
    e.setKnob (knob); e.reset();
    const int n = 8192; std::vector<float> x ((size_t) n);
    for (int i = 0; i < n; ++i) x[(size_t) i] = (float) (amp * std::sin (2.0 * M_PI * f * i / sr));
    for (int i = 0; i < n; ++i) x[(size_t) i] = e.processSample (x[(size_t) i]);
    double s = 0.0; int c = 0;
    for (int i = n / 2; i < n; ++i) { double v = (double) x[(size_t) i]; s += v * v; ++c; }
    return std::sqrt (s / c);
}

static void testHazeLowCutoffAttenuatesHighs()
{
    // A 3 kHz tone: with the knob low (cutoff ~66 Hz) it is far above cutoff and heavily
    // attenuated; with the knob high (cutoff ~5 kHz) it sits below cutoff and passes. Both
    // knob positions are below fs/4 so the SVF stays in its stable region.
    const double lo = engineToneRms (2.0, 3000.0);
    const double hi = engineToneRms (8.0, 3000.0);
    CHECK (std::isfinite (lo) && std::isfinite (hi));
    CHECK (hi > lo * 4.0);                       // open filter passes much more HF than closed
}

static void testHazeResonanceModesDistinct()
{
    // The 4 resonance modes must map to 4 distinct, finite Q values (the control does
    // something). Direction/strength is a separate voicing concern.
    HazeDriver e; e.setSampleRate (44100.0); e.setKnob (5.0);
    double q[4];
    for (int m = 0; m < 4; ++m) { e.setResonanceMode (m); q[m] = e.currentQ(); }
    for (int m = 0; m < 4; ++m) CHECK (std::isfinite (q[m]) && q[m] > 0.0);
    CHECK (q[0] != q[1] && q[1] != q[2] && q[2] != q[3]);   // four distinct settings
}

static void testHazeFiniteSweep()
{
    // Every SR x knob x resonance x order must stay finite and bounded on hot input.
    // This is the safety net for filter stability across the whole control surface.
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (int order = 0; order <= 2; ++order)
            for (int res = 0; res <= 3; ++res)
                for (double k = 0.0; k <= 10.0001; k += 1.0)
                {
                    HazeDriver e; e.setSampleRate (sr); e.setFilterOrder (order);
                    e.setResonanceMode (res); e.setKnob (k); e.reset();
                    std::vector<float> x (2048);
                    for (int i = 0; i < 2048; ++i)
                        x[(size_t) i] = (float) (0.9 * std::sin (i * 0.21) + 0.3 * std::sin (i * 1.7));
                    bool ok = true;
                    for (int i = 0; i < 2048; ++i)
                    {
                        const float y = e.processSample (x[(size_t) i]);
                        ok = ok && std::isfinite (y) && std::fabs (y) < 64.0;
                    }
                    if (!ok) std::printf ("  (diverged: sr=%g order=%d res=%d knob=%g)\n", sr, order, res, k);
                    CHECK (ok);
                }
}

static void testHazeDeterminism()
{
    HazeDriver a, b;
    a.setSampleRate (44100.0); b.setSampleRate (44100.0);
    a.setKnob (6.3); b.setKnob (6.3);
    a.setResonanceMode (2); b.setResonanceMode (2);
    a.reset(); b.reset();
    std::vector<float> xa (512), xb (512);
    bool same = true;
    for (int i = 0; i < 512; ++i)
    {
        const float in = (float) std::sin (i * 0.3);
        same = same && (a.processSample (in) == b.processSample (in));
    }
    CHECK (same);
}

static void testHazeCutoffMapping()
{
    HazeDriver e; e.setSampleRate (96000.0);
    e.setKnob (0.0);  CHECK_NEAR (e.currentCutoffHz(), 15.625, 0.5);     // bottom of the map
    e.setKnob (10.0); CHECK (e.currentCutoffHz() > 19000.0);             // top (clamped < Nyquist)
}

// =====================================================================
// PROCESSOR
// =====================================================================
static void setChoice (HazeAudioProcessor& p, const char* id, int idx, int nChoices)
{
    if (auto* prm = p.apvts.getParameter (id))
        prm->setValueNotifyingHost ((float) idx / (float) (nChoices - 1));
}

static void setParam (HazeAudioProcessor& p, const char* id, float norm)
{
    if (auto* prm = p.apvts.getParameter (id)) prm->setValueNotifyingHost (norm);
}

static void testProcessorPaths()
{
    HazeAudioProcessor p;
    p.prepareToPlay (44100.0, 512);
    juce::MidiBuffer midi;

    // Every resonance mode at the default (fully open) cutoff stays finite.
    for (int res = 0; res <= 3; ++res)
    {
        setChoice (p, "resonance", res, 4);
        juce::AudioBuffer<float> buf (2, 512);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 512; ++i) buf.setSample (ch, i, (float) (0.4 * std::sin (i * 0.27)));
        p.processBlock (buf, midi);
        bool ok = true;
        for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < 512; ++i) ok = ok && std::isfinite (buf.getSample (ch, i));
        CHECK (ok);
    }

    // extra-channel defensive copy: 3-ch buffer
    juce::AudioBuffer<float> big (3, 256);
    big.clear();
    for (int i = 0; i < 256; ++i) big.setSample (0, i, (float) std::sin (i * 0.2));
    p.processBlock (big, midi);
    CHECK (std::isfinite (big.getSample (2, 10)));
}

static void testProcessorBypass()
{
    juce::MidiBuffer midi;

    // bypass on -> output is the dry input, sample-exact (HazeDriver returns the input
    // verbatim under bypass while keeping its filter state warm).
    HazeAudioProcessor p; p.prepareToPlay (44100.0, 512);
    setParam (p, "cutoff", 0.3f);                                 // make wet != dry
    setParam (p, "bypass", 1.0f);

    juce::AudioBuffer<float> buf (2, 512);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 512; ++i) buf.setSample (ch, i, (float) (0.3 * std::sin (i * 0.21)));
    juce::AudioBuffer<float> in; in.makeCopyOf (buf);
    p.processBlock (buf, midi);
    bool same = true;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 512; ++i) same = same && (buf.getSample (ch, i) == in.getSample (ch, i));
    CHECK (same);

    // bypass off + a closed filter -> output differs from dry (engine actually processed)
    HazeAudioProcessor q; q.prepareToPlay (44100.0, 512);
    setParam (q, "cutoff", 0.3f);
    juce::AudioBuffer<float> buf2 (2, 512);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 512; ++i) buf2.setSample (ch, i, (float) (0.3 * std::sin (i * 0.21)));
    juce::AudioBuffer<float> in2; in2.makeCopyOf (buf2);
    q.processBlock (buf2, midi);
    bool differs = false;
    for (int i = 0; i < 512; ++i) differs = differs || (buf2.getSample (0, i) != in2.getSample (0, i));
    CHECK (differs);
}

static void testProcessorBusLayouts()
{
    HazeAudioProcessor p;
    auto mk = [] (const juce::AudioChannelSet& in, const juce::AudioChannelSet& out)
    {
        juce::AudioProcessor::BusesLayout L;
        L.inputBuses .add (in);
        L.outputBuses.add (out);
        return L;
    };
    CHECK ( p.isBusesLayoutSupported (mk (juce::AudioChannelSet::stereo(), juce::AudioChannelSet::stereo())));
    CHECK ( p.isBusesLayoutSupported (mk (juce::AudioChannelSet::mono(),   juce::AudioChannelSet::mono())));
    CHECK (!p.isBusesLayoutSupported (mk (juce::AudioChannelSet::stereo(), juce::AudioChannelSet::mono())));
    CHECK (!p.isBusesLayoutSupported (mk (juce::AudioChannelSet::create5point1(), juce::AudioChannelSet::create5point1())));
}

static void testProcessorStateRoundTrip()
{
    HazeAudioProcessor a;
    setParam (a, "cutoff", 0.42f);
    setChoice (a, "resonance", 2, 4);
    setParam (a, "bypass", 1.0f);
    juce::MemoryBlock mb;
    a.getStateInformation (mb);
    CHECK (mb.getSize() > 0);

    HazeAudioProcessor b;
    b.setStateInformation (mb.getData(), (int) mb.getSize());
    CHECK_NEAR (b.apvts.getRawParameterValue ("cutoff")->load(),
                a.apvts.getRawParameterValue ("cutoff")->load(), 1e-3);
    CHECK_NEAR (b.apvts.getRawParameterValue ("resonance")->load(),
                a.apvts.getRawParameterValue ("resonance")->load(), 1e-3);
    CHECK_NEAR (b.apvts.getRawParameterValue ("bypass")->load(),
                a.apvts.getRawParameterValue ("bypass")->load(), 1e-3);

    b.setStateInformation (nullptr, 0);                               // garbage -> no-op branch
}

static void testProcessorMetaAndEntryPoint()
{
    HazeAudioProcessor p;
    CHECK (p.getName() == "Haze");
    CHECK (!p.acceptsMidi());
    CHECK (!p.producesMidi());
    CHECK (!p.isMidiEffect());
    CHECK_NEAR (p.getTailLengthSeconds(), 0.0, 1e-12);
    CHECK (p.getNumPrograms() == 1);
    CHECK (p.getCurrentProgram() == 0);
    p.setCurrentProgram (0);
    CHECK (p.getProgramName (0).isNotEmpty());
    p.changeProgramName (0, "x");
    CHECK (p.hasEditor());
    p.releaseResources();

    // cutoff display helper: 0 -> ~16 Hz, 10 -> kHz string
    CHECK (HazeAudioProcessor::cutoffToHzString (0.0).contains ("Hz"));
    CHECK (HazeAudioProcessor::cutoffToHzString (10.0).contains ("kHz"));

    juce::AudioProcessor* viaFactory = createPluginFilter();          // plugin entry point
    CHECK (viaFactory != nullptr);
    delete viaFactory;
}

// =====================================================================
// EDITOR (needs the GUI message manager)
// =====================================================================
static void testEditor()
{
    HazeAudioProcessor p;
    p.prepareToPlay (44100.0, 512);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());   // ctor: setup + setSize -> resized
    CHECK (ed != nullptr);
    CHECK (ed->getWidth() > 0 && ed->getHeight() > 0);

    ed->setSize (400, 520);                                              // trigger resized() again

    juce::Image img (juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true);
    juce::Graphics g (img);
    ed->paint (g);                                                       // cover paint()
    CHECK (img.getWidth() == ed->getWidth());

    // second editor with bypass on -> covers the LED's powered-off branch on next timer tick
    setParam (p, "bypass", 1.0f);
    std::unique_ptr<juce::AudioProcessorEditor> ed2 (p.createEditor());
    CHECK (ed2 != nullptr);
}

// Offscreen UI render -> PNG (README screenshot). Guarded by HAZE_RENDER_PNG so it
// never runs in a normal CTest invocation. Renders the WHOLE component tree
// (paintEntireComponent), not just the editor's own paint(), so the knob, resonance
// box, power button, LED and labels all appear. Params are set before the editor is
// built so the attachments initialise the controls to these values.
static int renderScreenshot (const char* path)
{
    HazeAudioProcessor p;
    p.prepareToPlay (44100.0, 512);

    if (auto* c = p.apvts.getParameter ("cutoff"))    c->setValueNotifyingHost (0.70f);  // ~70% open
    if (auto* r = p.apvts.getParameter ("resonance")) r->setValueNotifyingHost (1.0f);   // High

    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    if (ed == nullptr) { std::printf ("render: null editor\n"); return 1; }
    ed->setSize (ed->getWidth(), ed->getHeight());   // ensure resized() laid children out

    // Render at 2x: the UI bitmaps are authored @2x (background is 840x1120), so this
    // keeps them pixel-perfect while the vector title text rasterises crisp (1x aliased
    // the thin brush-script strokes).
    const int scale = 2;
    juce::Image img (juce::Image::ARGB, ed->getWidth() * scale, ed->getHeight() * scale, true);
    {
        juce::Graphics g (img);
        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
        g.addTransform (juce::AffineTransform::scale ((float) scale));
        ed->paintEntireComponent (g, false);         // background + every child control
    }

    juce::File out = juce::File::isAbsolutePath (path)
                       ? juce::File (path)
                       : juce::File::getCurrentWorkingDirectory().getChildFile (path);
    out.getParentDirectory().createDirectory();
    out.deleteFile();
    juce::FileOutputStream os (out);
    if (os.failedToOpen()) { std::printf ("render: cannot open %s\n", out.getFullPathName().toRawUTF8()); return 1; }
    juce::PNGImageFormat png;
    const bool ok = png.writeImageToStream (img, os);
    std::printf ("render: %s %s (%dx%d)\n", ok ? "wrote" : "FAILED",
                 out.getFullPathName().toRawUTF8(), img.getWidth(), img.getHeight());
    return ok ? 0 : 1;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;   // message manager for the editor/components

    if (const char* png = std::getenv ("HAZE_RENDER_PNG"))
        return renderScreenshot (png);

    testHazeLowCutoffAttenuatesHighs();
    testHazeResonanceModesDistinct();
    testHazeFiniteSweep();
    testHazeDeterminism();
    testHazeCutoffMapping();

    testProcessorPaths();
    testProcessorBypass();
    testProcessorBusLayouts();
    testProcessorStateRoundTrip();
    testProcessorMetaAndEntryPoint();

    testEditor();

    std::printf ("\n%s : %d/%d checks passed\n", g_fail == 0 ? "PASS" : "FAIL", g_total - g_fail, g_total);
    return g_fail == 0 ? 0 : 1;
}
