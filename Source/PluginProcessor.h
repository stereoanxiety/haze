#pragma once

#include <JuceHeader.h>
#include "DSP/HazeDriver.h"

// Haze — single-knob resonant filter (HazeDriver). A "Cutoff" macro (0..10) sweeps the
// engine's exponential cutoff map; a 4-mode "Resonance" toggle sets the Q. No oversampling,
// no auto-gain, no dry/wet mix. See DSP/HazeDriver.h.
class HazeAudioProcessor : public juce::AudioProcessor
{
public:
    HazeAudioProcessor();
    ~HazeAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Haze"; }
    bool acceptsMidi()  const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState apvts;

    // The "Cutoff" 0..10 knob position maps exponentially to a frequency. Shared by the
    // parameter's value-display and the editor's knob readout so both show the same Hz.
    static juce::String cutoffToHzString (double knob0to10);

    // Output peak for the front-panel metering LED. processBlock keeps the running max;
    // the editor's timer drains it (exchange -> 0) each frame so no transient is missed
    // between repaints. Lock-free.
    float fetchPeak() noexcept { return uiLevel.exchange (0.0f, std::memory_order_relaxed); }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    std::atomic<float> uiLevel { 0.0f };           // output peak hold (drained by the UI)

    std::array<HazeDriver, 2> engines;             // one per channel (independent filter state)
    std::atomic<float>* cutoffParam    = nullptr;
    std::atomic<float>* resonanceParam = nullptr;  // choice index 0..3 (Off/Low/Mid/High)
    std::atomic<float>* bypassParam    = nullptr;  // A/B compare (engine stays warm)

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HazeAudioProcessor)
};
