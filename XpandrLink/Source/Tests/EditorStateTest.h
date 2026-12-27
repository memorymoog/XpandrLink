/*
  EditorStateTest.h
  Drives the real editor component: whatever is on screen must be what gets saved, stored in
  the DAW project and sent as part of a multi -- also after the window was closed.
*/
#pragma once
#include <JuceHeader.h>
#include "MultiTransferTest.h"
#include "../Tabs/EditorTabComponent.h"

class EditorStateTest : public juce::UnitTest
{
public:
    EditorStateTest() : juce::UnitTest("Editor state", "Editor") {}
    using Rig = MultiTransferTest::Rig;
    using Bytes = std::vector<uint8_t>;

    static void pump(int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }
    static bool pumpUntilIdle(Rig& r, int maxMs = 15000)
    {
        for (int t = 0; t < maxMs; t += 10)
        {
            pump(10);
            auto rs = std::move(r.synth->replies);
            r.synth->replies.clear();
            for (const auto& m : rs)
                r.engine->processIncomingMessageForTest(nullptr,
                    juce::MidiMessage::createSysExMessage(m.data() + 1, (int)m.size() - 2));
            if (rs.empty() && r.engine->getMultiOp() == MidiEngine::MultiOp::idle && r.engine->getReadingVoice() < 0)
            {
                pump(50);
                return true;
            }
        }
        return false;
    }
    static HardwareKnob* findKnob(juce::Component& c, int paramID)
    {
        if (auto* k = dynamic_cast<HardwareKnob*>(&c)) if (k->paramID == paramID) return k;
        for (auto* child : c.getChildren())
            if (auto* k = findKnob(*child, paramID)) return k;
        return nullptr;
    }
    template <typename T> static T* findChild(juce::Component& c)
    {
        if (auto* t = dynamic_cast<T*>(&c)) return t;
        for (auto* child : c.getChildren())
            if (auto* t = findChild<T>(*child)) return t;
        return nullptr;
    }
    static uint8_t raw(const Bytes& sysex, int i)
    {
        return sysex.size() == 399 ? (uint8_t)(sysex[(size_t)(6 + 2 * i)] | (sysex[(size_t)(7 + 2 * i)] << 7)) : 255;
    }
    // Value 60: ENV1 attack is param 131 / byte 61; ENV3 release is param 174 / byte 80.
    void edit(EditorTabComponent& ed, ModAssignmentLogic& logic)
    {
        auto turn = [&](int id, int v) {
            auto* k = findKnob(ed, id);
            expect(k != nullptr, "knob " + juce::String(id));
            if (k) k->setValue(v, juce::sendNotificationSync);
        };
        turn(40, 33); turn(131, 41); turn(174, 22);
        logic.onModulationAssigned(5, 4, 27);
        pump(300);
    }
    void expectEdits(const Bytes& s, const juce::String& where)
    {
        expectEquals((int)raw(s, 12), 33, where + ": filter freq");
        expectEquals((int)raw(s, 61), 41, where + ": env 1 attack");
        expectEquals((int)raw(s, 80), 22, where + ": env 3 release");
        bool routed = false;
        for (int i = 0; i < 20; ++i)
            routed = routed || (raw(s, 128 + 3 * i) == 5 && raw(s, 129 + 3 * i) == 27 && raw(s, 130 + 3 * i) == 4);
        expect(routed, where + ": modulation");
    }

    // The editor uses the user's settings file: mark its one-time notice as shown (a message
    // box would block a test run) and put the file back afterwards.
    struct SettingsGuard
    {
        juce::File file; juce::MemoryBlock before; bool existed;
        SettingsGuard()
        {
            juce::PropertiesFile::Options o;
            o.applicationName = "XpandrLink"; o.filenameSuffix = ".settings";
            o.osxLibrarySubFolder = "Application Support"; o.folderName = "XpandrLink";
            o.storageFormat = juce::PropertiesFile::storeAsXML;
            file = o.getDefaultFile();
            existed = file.loadFileAsData(before);
            juce::PropertiesFile p(o);
            p.setValue("ScratchpadNoticeShown", true);
            p.setValue("MidiOutput", "");
            p.save();
        }
        ~SettingsGuard() { if (existed) file.replaceWithData(before.getData(), before.getSize()); else file.deleteFile(); }
    };

    void runTest() override
    {
        SettingsGuard settings;
        beginTest("edits survive saving, closing the window, and the project");
        {
            Rig r; ModAssignmentLogic logic;
            auto ed = std::make_unique<EditorTabComponent>(*r.engine, logic);
            r.engine->setMidiOutput("Fake Xpander");
            r.engine->loadInitPatch();
            pump(100);
            edit(*ed, logic);
            expectEdits(ed->buildCurrentPatchSysex(), "save");
            expectEdits(r.engine->getCachedPatch(), "project");
            ed.reset();
            ed = std::make_unique<EditorTabComponent>(*r.engine, logic);
            pump(200);
            expectEdits(ed->buildCurrentPatchSysex(), "after reopening");
        }

        beginTest("edits to a voice belong to the multi");
        {
            Rig r; ModAssignmentLogic logic;
            EditorTabComponent ed(*r.engine, logic);
            r.engine->setMidiOutput("Fake Xpander");
            r.engine->loadInitPatch();
            for (auto& v : r.synth->liveVoices) v = r.engine->getCachedPatch();   // free modulation slots
            r.engine->readMulti();     expect(pumpUntilIdle(r));
            r.engine->selectVoice(2);  expect(pumpUntilIdle(r));
            const auto before = r.engine->getCurrentMulti();
            edit(ed, logic);
            const auto after = r.engine->getCurrentMulti();
            expectEdits(after.voices[2], "multi, voice 3");
            for (size_t v : { 0u, 1u, 3u, 4u, 5u }) expect(after.voices[v] == before.voices[v], "other voices untouched");

            // Saving keeps what the plugin holds, whatever the synth reports for the same
            // things, and picks up only settings the plugin doesn't follow.
            for (int v = 0; v < 6; ++v) r.engine->setMultiSetting(MultiSnapshot::Volume, v, 10 + v);
            r.engine->readMulti(true); expect(pumpUntilIdle(r));
            r.synth->liveMulti[9] = 1;       // the synth lost voice 4's volume...
            r.synth->liveMulti[28] = 20;     // ...and voice 3's input was changed on its panel
            for (auto& v : r.synth->liveVoices) v = MultiTransferTest::makePatch("WRONG", 3);
            r.engine->readMulti(true); expect(pumpUntilIdle(r));
            const auto saved = r.engine->getCurrentMulti();
            for (int v = 0; v < 6; ++v) expectEquals(saved.volume(v), 10 + v);
            expectEquals(saved.source(2), juce::String("CH 12"));
            expect(saved.voices == after.voices);
            expectEquals(r.engine->getActiveVoice(), 2);

            r.engine->loadMulti(r.engine->getCurrentMulti());   // SEND TO SYNTH
            expect(pumpUntilIdle(r));
            expectEdits(r.synth->liveVoices[2], "synth after SEND");
        }

        beginTest("picking a patch in the MULTI pane selects its voice, and names stay in step");
        {
            Rig r; ModAssignmentLogic logic;
            EditorTabComponent ed(*r.engine, logic);
            ed.setSize(1280, 800);
            r.engine->setMidiOutput("Fake Xpander");
            r.engine->readMulti(false, 0); expect(pumpUntilIdle(r));
            auto* pane    = findChild<MultiPanel>(ed);
            auto* title   = findChild<TitleBarComponent>(ed);
            expect(pane != nullptr && title != nullptr);
            pane->clickRow(3, true); expect(pumpUntilIdle(r)); pump(100);
            expectEquals(r.engine->getActiveVoice(), 3);
            auto* browser = findChild<PatchBrowserPanel>(ed);
            expect(browser != nullptr && browser->isVisible());
            expectEquals(title->getPatchName(), juce::String("LIVE4"));

            const auto patch = MultiTransferTest::makePatch("NEWBASS", 9);
            r.engine->loadPatchFromMemory(patch.data(), patch.size());
            r.engine->sendPatchToSynth();
            pump(400);
            expectEquals(title->getPatchName(), juce::String("NEWBASS"));
            expectEquals(r.engine->getCurrentMulti().voiceName(3), juce::String("NEWBASS"));

            browser->onPatchRenamed("RENAMED");          // Save As or Rename in the browser
            pump(300);
            expectEquals(title->getPatchName(), juce::String("RENAMED"));
            expectEquals(r.engine->getCurrentMulti().voiceName(3), juce::String("RENAMED"));

            pane->clickRow(0, true); expect(pumpUntilIdle(r)); pump(100);
            expect(browser->isVisible(), "stays open for the next voice");
            expectEquals(title->getPatchName(), juce::String("LIVE1"));
            r.engine->selectVoice(3); expect(pumpUntilIdle(r)); pump(100);
            expectEquals(title->getPatchName(), juce::String("RENAMED"));

            // PAN is a drop-down of the eight positions, and follows the synth's panel.
            juce::Array<VfdDropdown*> pans;
            for (auto* c : pane->getChildren()) if (auto* d = dynamic_cast<VfdDropdown*>(c)) pans.add(d);
            expectEquals(pans.size(), 6);
            expect(pans[1]->isVisible());
            pans[1]->onChange(MultiSnapshot::kPanDirect); pump(1200);
            expectEquals((int)r.synth->liveMulti[13], 7);
            const uint8_t page[] = { 0x10, 0x02, 0x0B, 0x61, 0x00 }, turn[] = { 0x10, 0x02, 0x0A, 0x00, 0x19, 0x00, 0x7E, 0x01, 0x00, 0x00 };
            r.engine->processIncomingMessageForTest(nullptr, juce::MidiMessage::createSysExMessage(page, 5));
            r.engine->processIncomingMessageForTest(nullptr, juce::MidiMessage::createSysExMessage(turn, 10));
            pump(100);
            expectEquals(pans[1]->getSelectedIndex(), 5);

            pane->clickRow(3, true); pump(100);
            expect(!browser->isVisible(), "same patch name again closes it, like the one at the top");
            pane->clickRow(3, true); pump(100);
            expect(browser->isVisible(), "and again opens it");
            browser->setVisible(false);
            pane->clickRow(5, false); expect(pumpUntilIdle(r)); pump(100);
            expectEquals(r.engine->getActiveVoice(), 5, "clicking elsewhere in a row just selects the voice");
            expect(!browser->isVisible());

            r.engine->setMidiOutput("Fake Xpander");
            expect(r.engine->isMultiLive(), "reopening the window sets the same port again");
            r.engine->setMidiOutput("Another Synth");
            expect(!r.engine->isMultiLive());
        }

        beginTest("the same patch in all six voices is saved in all six");
        {
            Rig r; ModAssignmentLogic logic;
            EditorTabComponent ed(*r.engine, logic);
            r.engine->setMidiOutput("Fake Xpander");
            r.engine->readMulti(); expect(pumpUntilIdle(r));
            const auto init = MultiTransferTest::makePatch("INIT", 9);
            for (int v = 0; v < 6; ++v)
            {
                r.engine->selectVoice(v); expect(pumpUntilIdle(r));
                r.engine->loadPatchFromMemory(init.data(), init.size());
                r.engine->sendAllNotesOff();
                r.engine->sendPatchToSynth();
                pump(400);
            }
            r.engine->readMulti(true); expect(pumpUntilIdle(r));
            for (int v = 0; v < 6; ++v)
            {
                expectEquals(r.engine->getCurrentMulti().voiceName(v), juce::String("INIT"));
                expect(MultiTransferTest::sameSound(r.synth->liveVoices[(size_t)v], init), "synth voice " + juce::String(v + 1));
                expect(MultiTransferTest::sameSound(r.engine->getCurrentMulti().voices[(size_t)v], init),
                       "untouched bytes stay exactly as loaded");
            }
        }
    }
};

static EditorStateTest editorStateTest;
