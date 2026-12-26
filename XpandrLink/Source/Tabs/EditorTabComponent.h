#pragma once
#include <JuceHeader.h>
#include <atomic>
#include <unordered_map>
#include <vector>
#include <map>
#include <array>
#include "../Engine/MidiEngine.h"
#include "../UI/ModAssignmentLogic.h"
#include "PatchOrchestrator.h"
#include "../UI/VoiceArchitectureComponent.h"
#include "../UI/FullModMatrixPanel.h"
#include "../UI/AdvancedParamsPanel.h"
#include "../Data/PatchLibrary.h"
#include "../UI/PatchBrowserPanel.h"
#include "../UI/RandomizerPanel.h"
#include "../UI/MorphPanel.h"
#include "../UI/RndMorphPanel.h"
#include "../UI/CcMapPanel.h"
#include "../UI/MidiSettingsPanel.h"
#include "../UI/ModulationBridgePanel.h"
#include "../UI/MultiPanel.h"
#include "../UI/HardwareButtonLookAndFeel.h"
#include "../UI/TitleBarComponent.h"
#include "../UI/BottomPaneManager.h"

class EditorTabComponent : public juce::Component, public MidiEngine::Listener, private juce::Timer
{
public:
    EditorTabComponent(MidiEngine& e, ModAssignmentLogic& modLogic);
    ~EditorTabComponent() override;

    void paint(juce::Graphics&) override;
    void resized() override;

    void onMidiActivity(bool isInput) override;
    void onPatchReceived(const std::vector<uint8_t>& rawPatchBytes, int progNum) override;
    void onParameterChangedFromHardware(int page, int paramCol, int value, bool isDelta, bool isButton) override;
    void onStatusUpdate(const juce::String& msg) override;
    void onProgramChangeReceived(int programNumber) override;
    void onMidiOutputChanged(const juce::String& name) override;
    void onSynthInputDetected(const juce::String& portName) override;
    void onSysexIDDetected(int id) override;
    void onModulationEditFromHardware(const MidiEngine::ModEdit& edit) override;
    void onPatchSentToSynth(int programNumber) override;
    void onVoiceStateChanged(bool readFailed) override;
    void onMultiSettingsChanged() override;
    void onMultiStateChanged(bool finished, const juce::String& error) override;

    std::vector<uint8_t> buildCurrentPatchSysex() const;

private:
    // The title bar's VFD number and the hidden programSelector combo box are two
    // separate stores of "current patch number" — prev/next nav reads programSelector,
    // while the VFD display reads titleBar_. Every code path that changes the current
    // patch number must go through here so the two never drift apart (they did: loading
    // a specific patch by number, then by hardware/library, left programSelector stale,
    // so the next ◀/▶ click jumped from whatever programSelector last held).
    void setCurrentProgramNumber(int progNum);

    // ---- Patch assembly (shared by save and randomizer) --------------------
    // Current {paramID -> value} from lastRawPatch overlaid with live UI values.
    std::map<int,int> currentParamMap() const;

    // ---- Randomizer (TASK-0) -----------------------------------------------
    void doNudge();
    void doRandomize();
    void doRevert();
    std::array<uint8_t,60> currentModBytes() const;

    MidiEngine&         midiEngine;
    ModAssignmentLogic& modAssignmentLogic;
    PatchOrchestrator   patchOrchestrator_;
    std::unique_ptr<juce::PropertiesFile> appProperties;

    // Declared before the buttons so it outlives them (members destruct in reverse order).
    HardwareButtonLookAndFeel hwButtonLF_;

    PatchLibrary patchLibrary_;
    std::unique_ptr<PatchBrowserPanel> patchBrowserPanel_;
    void ensurePatchBrowserPanel();   // lazily constructs + wires patchBrowserPanel_ if it doesn't exist yet
    void openOrClosePatchBrowser();
    void showPatchBrowser();
    void choosePatchForVoice(int voice);   // select it, then open the browser
    int  browserForVoice_ = -1;            // waiting for this voice to be selected
    void openMorphBBrowser();
    void openTimbreSpace();   // snapshot baseline + rebuild the space from the library view
    void rebuildTimbreSpacePatches();   // rebuild patch set only (Refresh) — leaves Undo baseline alone
    void loadPatchFromHardware(int progNum);  // TASK-05: inline-edit patch number → load from hardware
    // The one path for adding a modulation routing from any part of the UI.
    void createRouting(int srcIdx, int destIdx, int amount);
    // False (with a message) if the synth can't take this routing.
    bool checkRoutingAllowed(int srcIdx, int destIdx, bool isNew);
    void confirmThenRun(const juce::String& title, const juce::String& message,
                        const juce::String& okText, std::function<void()> onConfirm);
    void initPatchWithConfirm();
    void tuneAllWithConfirm();

    void loadSettings();
    void saveSettings();

    // MIDI controls (hidden, kept for settings persistence)
    juce::ComboBox midiInputSelector, midiOutputSelector, idSelector, programSelector;
    juce::TextButton clearLogButton, getPatchButton{"Get Patch"};

    std::unique_ptr<TitleBarComponent> titleBar_;

    juce::String currentPatchName{"--------"};
    std::vector<uint8_t> lastRawPatch;
    // What the controls produced right after lastRawPatch was shown. Only what differs from
    // this was edited; everything else keeps the bytes the synth sent.
    std::vector<uint8_t> uiBaseline_;
    int  shownGeneration_ = -1;
    void timerCallback() override { syncEdits(); }
    void syncEdits();

    // Main content pages
    std::unique_ptr<VoiceArchitectureComponent> voiceArch;
    std::unique_ptr<FullModMatrixPanel>  fullModMatrix;
    std::unique_ptr<AdvancedParamsPanel> advancedPanel;
    std::unique_ptr<RandomizerPanel>     randomizerPanel_;
    std::unique_ptr<MorphPanel>          morphPanel_;
    std::unique_ptr<RndMorphPanel>       rndMorphPanel_;
    std::unique_ptr<PatchBrowserPanel>   morphBBrowserPanel_;
    std::unique_ptr<CcMapPanel>          ccMapPanel_;
    std::unique_ptr<MidiSettingsPanel>   midiSettingsPanel_;
    std::unique_ptr<ModulationBridgePanel> bridgePanel_;
    std::unique_ptr<MultiPanel> multiPanel_;
    std::unique_ptr<class TimbreSpacePanel> timbreSpacePanel_;

    // Bottom pane toggle buttons (nav bar)
    juce::TextButton btnMod{"Mod"}, btnBridge{"BRIDGE"}, btnMulti{"MULTI"}, btnAdv{"PAGE2"}, btnRndMorph{"RND/MORPH"}, btnSpace{"SPACE"}, btnCc{"CC"}, btnMidi{"MIDI"};
    juce::TextButton btnInit_{"INIT PATCH"}, btnMute_{"MUTE"}, btnTuneAll_{"TUNE ALL"};
    BottomPaneManager bottomPaneManager_;

    // Covers the editor while a voice is being read, so an edit can't slip in between the
    // store and the dump and then be shown as undone.
    struct BusyOverlay : juce::Component
    {
        juce::String text;
        void paint(juce::Graphics& g) override
        {
            g.fillAll(juce::Colours::black.withAlpha(0.45f));
            g.setColour(juce::Colour(0xffbfffd7));
            g.setFont(juce::Font(juce::FontOptions(20.0f, juce::Font::bold)));
            g.drawText(text, getLocalBounds(), juce::Justification::centred);
        }
    };
    BusyOverlay busyOverlay_;
    void selectVoiceTab(int voice);
    void updateBusyOverlay();

    juce::TextEditor logEditor;
    juce::StringArray lastLogLines;   // ring buffer — capped at kLogCap entries
    static constexpr int kLogCap = 200;

    // Pre-built per-page param lookup — replaces O(350) linear scan in onParameterChangedFromHardware.
    std::unordered_map<int, std::vector<const XpanderParam*>> paramsByPage_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EditorTabComponent)
};
