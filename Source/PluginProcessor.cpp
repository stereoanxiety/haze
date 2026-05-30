#include "PluginProcessor.h"
#include "PluginEditor.h"

HazeAudioProcessor::HazeAudioProcessor()
    : AudioProcessor (BusesProperties()
        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMS", createLayout())
{
    cutoffParam    = apvts.getRawParameterValue ("cutoff");
    resonanceParam = apvts.getRawParameterValue ("resonance");
    bypassParam    = apvts.getRawParameterValue ("bypass");
}

// knob 0..10 -> Hz (exponential map, 15.625 -> 21357.44 Hz; matches HazeDriver).
juce::String HazeAudioProcessor::cutoffToHzString (double knob0to10)
{
    const double k  = juce::jlimit (0.0, 10.0, knob0to10) / 10.0;
    const double hz = 15.625 * std::pow (21357.44 / 15.625, k);
    if (hz >= 1000.0)
        return juce::String (hz / 1000.0, 2) + " kHz";
    return juce::String (juce::roundToInt (hz)) + " Hz";
}

juce::AudioProcessorValueTreeState::ParameterLayout HazeAudioProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // The single macro: Cutoff 0..10. Default fully open (10).
    layout.add (std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { "cutoff", 1 }, "Cutoff",
        juce::NormalisableRange<float> (0.0f, 10.0f, 0.01f), 10.0f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction ([](float v, int){ return cutoffToHzString ((double) v); })));

    // Resonance strength selector (sets the filter Q). Default Low.
    layout.add (std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { "resonance", 1 }, "Resonance",
        juce::StringArray { "Off", "Low", "Mid", "High" }, 1));

    // A/B compare. When on the plugin outputs the dry input (default off). HazeDriver keeps
    // its filter state warm under bypass, so toggling is click-free.
    layout.add (std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID { "bypass", 1 }, "A/B Bypass", false));

    return layout;
}

void HazeAudioProcessor::prepareToPlay (double sampleRate, int /*samplesPerBlock*/)
{
    for (auto& e : engines)
    {
        e.setSampleRate (sampleRate);
        e.setFilterOrder (HazeDriver::k12dB);   // single fixed slope (no order control)
        e.reset();
    }
}

bool HazeAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& in  = layouts.getMainInputChannelSet();
    const auto& out = layouts.getMainOutputChannelSet();
    if (in != out) return false;
    return in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
}

void HazeAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numCh  = buffer.getNumChannels();
    const int numSmp = buffer.getNumSamples();

    // Pull the parameters once per block; HazeDriver smooths its coefficients internally
    // (10 ms TC), so per-block target updates are already zipper-free.
    const double cutoff    = cutoffParam    ? (double) cutoffParam->load()                  : 10.0;
    const int    resonance = resonanceParam ? juce::roundToInt (resonanceParam->load())     : 1;
    const bool   bypassed  = bypassParam && bypassParam->load() > 0.5f;

    const int n = juce::jmin (numCh, (int) engines.size());
    for (int ch = 0; ch < n; ++ch)
    {
        auto& e = engines[(size_t) ch];
        e.setKnob (cutoff);
        e.setResonanceMode (resonance);
        e.setBypass (bypassed);

        float* d = buffer.getWritePointer (ch);
        for (int i = 0; i < numSmp; ++i)
            d[i] = e.processSample (d[i]);
    }

    // duplicate processed channel 0 into any extra channels (defensive)
    for (int ch = n; ch < numCh; ++ch)
        buffer.copyFrom (ch, 0, buffer, 0, 0, numSmp);

    // Front-panel metering LED: keep the running peak of the heard output. The editor
    // drains this each frame and applies its own attack/release ballistics.
    const float blockPeak = buffer.getMagnitude (0, numSmp);
    uiLevel.store (juce::jmax (uiLevel.load (std::memory_order_relaxed), blockPeak),
                   std::memory_order_relaxed);
}

juce::AudioProcessorEditor* HazeAudioProcessor::createEditor()
{
    return new HazeAudioProcessorEditor (*this);
}

void HazeAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    if (auto state = apvts.copyState(); state.isValid())
        if (auto xml = state.createXml())
            copyXmlToBinary (*xml, destData);
}

void HazeAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

// JUCE entry point
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new HazeAudioProcessor();
}
