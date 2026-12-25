#pragma once
#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <functional>

// Twenty continuous modulation lanes: DAW parameter in, MIDI controller out.
//
//   Lanes 0-17:  voice 1..6 x { Lev1, Ped1, Press }  -> that voice's own MIDI channel
//   Lanes 18-19: Lev2, Ped2 (one shared value for all voices) -> the basic channel
//
// Continuous modulation never goes out as SysEx edits: those flip the synth's display pages
// and back it up for many seconds. Lanes are also completely independent of the voice tab
// selected in the editor.
//
// Knows nothing about plug-in formats (values arrive via setTarget) or MIDI ports (messages
// leave via the send function), so VST3 and any later CLAP build share it unchanged.
//
// Threads: setTarget from any thread incl. realtime audio; tick on the timer thread;
// everything the UI reads is atomic.
class ModulationBridge : private juce::HighResolutionTimer
{
public:
    enum Source { Lev1 = 0, Ped1, Press, Lev2, Ped2, numSources };

    static constexpr int kNumVoices     = 6;
    static constexpr int kNumLanes      = kNumVoices * 3 + 2;
    static constexpr int kPitchBend     = 128;   // controller numbers 0-121 are MIDI CCs
    static constexpr int kPressure      = 129;
    static constexpr int kBasicChannel  = 1;

    // MIDI carries about 10 three-byte messages in 10 ms. Using at most 6 leaves room for
    // notes and edits; with every lane moving each still updates about 30 times a second.
    static constexpr int kTickMs            = 10;
    static constexpr int kMaxMessagesPerTick = 6;

    // Returns false if the message could not be sent (no port open); the lane stays pending.
    using SendFn = std::function<bool(const juce::MidiMessage&)>;

    explicit ModulationBridge(SendFn send) : send_(std::move(send))
    {
        const int defaults[numSources] = { kPitchBend, 4, kPressure, 1, 64 };
        for (int s = 0; s < numSources; ++s) controllers_[(size_t)s] = defaults[s];
        for (int i = 0; i < kNumLanes; ++i)  lanes_[(size_t)i].target = defaultValue(i);
    }
    ~ModulationBridge() override { stop(); }

    void start() { startTimer(kTickMs); }
    void stop()  { stopTimer(); }

    // ---- Lane identity -----------------------------------------------------------------
    static int    laneFor(int voice, Source s) { return voice * 3 + (int)s; }
    static Source sourceOf(int lane)  { return lane < 18 ? (Source)(lane % 3) : (Source)(lane - 15); }
    static int    voiceOf(int lane)   { return lane < 18 ? lane / 3 : -1; }
    static int    channelOf(int lane) { return lane < 18 ? voiceOf(lane) + 1 : kBasicChannel; }
    // Lev1 rests in the middle (it is the pitch lever); the others rest at zero.
    static bool   isBipolar(int lane)     { return sourceOf(lane) == Lev1; }
    static float  defaultValue(int lane)  { return isBipolar(lane) ? 0.5f : 0.0f; }

    static juce::String sourceName(Source s)
    {
        const char* n[] = { "Lev1", "Ped1", "Press", "Lev2", "Ped2" };
        return n[(int)s];
    }
    static juce::String laneName(int lane)
    {
        return (lane < 18 ? "V" + juce::String(voiceOf(lane) + 1) : juce::String("Global"))
             + " " + sourceName(sourceOf(lane));
    }
    // Permanent: hosts store modulation and automation against these.
    static juce::String laneId(int lane)
    {
        return "lane_" + laneName(lane).toLowerCase().replaceCharacter(' ', '_');
    }

    // ---- Controller assignment (must match MASTER > MIDI on the synth) -------------------
    int  getController(Source s) const { return controllers_[(size_t)s]; }
    void setController(Source s, int controller)
    {
        if (!((controller >= 0 && controller <= 121)
              || controller == kPitchBend || controller == kPressure)) return;
        controllers_[(size_t)s] = controller;
    }
    static juce::String controllerName(int c)
    {
        if (c == kPitchBend) return "Bender";
        if (c == kPressure)  return "Pressure";
        return "CC " + juce::String(c);
    }

    // ---- Values --------------------------------------------------------------------------
    void setTarget(int lane, float normalised)
    {
        if (lane >= 0 && lane < kNumLanes)
            lanes_[(size_t)lane].target.store(juce::jlimit(0.0f, 1.0f, normalised),
                                              std::memory_order_relaxed);
    }

    // What the monitor shows: the last value actually transmitted, and how many times.
    bool     hasSent(int lane) const   { return lanes_[(size_t)lane].count > 0; }
    float    sentValue(int lane) const { return lanes_[(size_t)lane].sent; }
    unsigned sendCount(int lane) const { return lanes_[(size_t)lane].count; }

    // One scheduling pass. Only the newest value of a lane is ever sent, unchanged values
    // are never repeated, and lanes take turns so none can starve another.
    void tick()
    {
        int budget = kMaxMessagesPerTick;
        for (int n = 0; n < kNumLanes && budget > 0; ++n)
        {
            const int i = (cursor_ + n) % kNumLanes;
            auto& lane = lanes_[(size_t)i];
            const int   controller = getController(sourceOf(i));
            const float target     = lane.target.load(std::memory_order_relaxed);
            const int   raw        = quantise(controller, target);
            const int   key        = (controller << 8) | raw;

            // A lane nobody has touched stays silent, so it never fights a real wheel or pedal.
            const int lastKey = lane.lastKey >= 0
                              ? lane.lastKey
                              : (controller << 8) | quantise(controller, defaultValue(i));
            if (key == lastKey) continue;

            if (!send_(makeMessage(controller, channelOf(i), raw))) return;
            lane.lastKey = key;
            lane.sent    = target;
            lane.count   = lane.count + 1;
            --budget;
            if (budget == 0) cursor_ = (i + 1) % kNumLanes;
        }
    }

    // Pitch bend keeps 8 bits because that is all the synth uses of it; CC and pressure have 7.
    static int quantise(int controller, float v)
    {
        return juce::roundToInt(v * (controller == kPitchBend ? 255.0f : 127.0f));
    }
    static juce::MidiMessage makeMessage(int controller, int channel, int raw)
    {
        if (controller == kPitchBend) return juce::MidiMessage::pitchWheel(channel, raw << 6);
        if (controller == kPressure)  return juce::MidiMessage::channelPressureChange(channel, raw);
        return juce::MidiMessage::controllerEvent(channel, controller, raw);
    }

private:
    struct Lane
    {
        std::atomic<float>    target { 0.0f };
        std::atomic<float>    sent   { 0.0f };
        std::atomic<unsigned> count  { 0 };
        int                   lastKey = -1;   // tick() only
    };

    void hiResTimerCallback() override { tick(); }

    SendFn send_;
    std::array<Lane, kNumLanes> lanes_;
    std::array<std::atomic<int>, numSources> controllers_;
    int cursor_ = 0;
};
