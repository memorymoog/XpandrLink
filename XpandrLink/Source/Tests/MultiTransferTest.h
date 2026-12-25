/*
  MultiTransferTest.h
  Runs whole-multi read and load against a simulated Xpander that follows the behaviour
  observed on the real one (December 2026):
    - a voice button ADDS to the Patch Edit selection
    - MULTI leaves Patch Edit; pressed with the multi already selected it toggles COMPARE
    - STORE saves the multi, or the one selected voice as a single patch
    - dumps go to stored memory only; a program change recalls them, into the selected voices
      in Patch Edit, or as a whole multi (with its stored patches) otherwise
*/
#pragma once
#include <JuceHeader.h>
#include <map>
#include <set>
#include "MockMidiBackend.h"
#include "../Engine/MidiEngine.h"
#include "../Data/MultiLibrary.h"

class MultiTransferTest : public juce::UnitTest
{
public:
    MultiTransferTest() : juce::UnitTest("Multi transfer", "MidiEngine") {}
    using Bytes = std::vector<uint8_t>;

    static Bytes makePatch(const juce::String& name, uint8_t fill)
    {
        Bytes p(399, 0);
        p[0] = 0xF0; p[1] = 0x10; p[2] = 0x02; p[3] = 0x01;
        for (size_t i = 6; i < 398; i += 2) p[i] = fill;
        p[398] = 0xF7;
        PatchSysexFile::embedNameIntoSysex(p, name);
        return p;
    }

    struct FakeXpander : MockMidiBackend
    {
        std::array<uint8_t, 58> liveMulti {}, storedView {};
        std::array<Bytes, 6> liveVoices;
        std::map<int, Bytes> singles;
        std::map<int, std::array<uint8_t, 58>> multis;
        std::set<int> selected;            // empty = the multi itself is selected
        bool compare = false, mute = false;
        int  compares = 0;
        std::vector<Bytes> replies;        // delivered by the test, outside the send

        void send(const juce::MidiMessage& m) override
        {
            MockMidiBackend::send(m);
            if (m.isProgramChange()) { recall(m.getProgramChangeNumber()); return; }
            if (!m.isSysEx()) return;
            const auto* d = m.getSysExData();
            const int   n = m.getSysExDataSize();
            if (d[2] == 0x0D)
            {
                const int mask = d[3] | (d[4] << 7);
                if (mask == 0x02) { if (selected.empty()) { compare = !compare; ++compares; } selected.clear(); }
                else for (int v = 0; v < 6; ++v) if (mask & (4 << v)) selected.insert(v);
            }
            else if (d[2] == 0x07)
            {
                if (selected.empty())           multis[d[3]] = compare ? storedView : liveMulti;
                else if (selected.size() == 1)  singles[d[3]] = liveVoices[(size_t)*selected.begin()];
            }
            else if (d[2] == 0x00 && !mute)
            {
                MultiSnapshot s;
                if (d[3] == 1) { s.settings = multis[d[4]]; replies.push_back(s.settingsMessage(2, d[4])); }
                else if (singles.count(d[4])) { auto p = singles[d[4]]; p[5] = d[4]; replies.push_back(p); }
            }
            else if (d[2] == 0x01)
            {
                MultiSnapshot s;
                if (s.readSettings(d, n)) multis[d[4]] = s.settings;
                else if (n == 397) { Bytes p { 0xF0 }; p.insert(p.end(), d, d + n); p.push_back(0xF7); singles[d[4]] = p; }
            }
        }
        void recall(int prog)
        {
            if (!selected.empty()) { for (int v : selected) liveVoices[(size_t)v] = singles[prog]; return; }
            liveMulti = multis[prog];
            compare = false;
            for (auto& v : liveVoices) v = singles[0];    // whatever its patch numbers point at
        }
    };

    struct Rig
    {
        FakeXpander* synth;
        std::unique_ptr<MidiEngine> engine;
        Rig()
        {
            auto s = std::make_unique<FakeXpander>();
            synth = s.get();
            synth->singles[0] = makePatch("WRONG", 1);
            for (int v = 0; v < 6; ++v) synth->liveVoices[(size_t)v] = makePatch("LIVE" + juce::String(v + 1), (uint8_t)(20 + v));
            for (int i = 0; i < 50; ++i) synth->liveMulti[(size_t)i] = (uint8_t)(i + 1);
            engine = std::make_unique<MidiEngine>(std::move(s));
            engine->setMidiOutput("Fake Xpander");
        }
        bool runUntilIdle(int maxMs = 15000)
        {
            const auto t0 = juce::Time::getMillisecondCounter();
            while (engine->getMultiOp() != MidiEngine::MultiOp::idle || engine->getReadingVoice() >= 0)
            {
                engine->drainSendQueueForTest();
                auto rs = std::move(synth->replies);
                synth->replies.clear();
                for (const auto& r : rs)
                    engine->processIncomingMessageForTest(nullptr,
                        juce::MidiMessage::createSysExMessage(r.data() + 1, (int)r.size() - 2));
                if (juce::Time::getMillisecondCounter() - t0 > (juce::uint32)maxMs) return false;
                juce::Thread::sleep(2);
            }
            return true;
        }
    };

    struct Watcher : MidiEngine::Listener
    {
        juce::String error; int patches = 0;
        void onMidiActivity(bool) override {}
        void onPatchReceived(const std::vector<uint8_t>&, int) override { ++patches; }
        void onParameterChangedFromHardware(int, int, int, bool, bool) override {}
        void onStatusUpdate(const juce::String&) override {}
        void onMultiStateChanged(bool, const juce::String& e) override { if (e.isNotEmpty()) error = e; }
    };

    static bool sameSound(const Bytes& a, const Bytes& b)
    {
        return a.size() == 399 && b.size() == 399 && std::equal(a.begin() + 6, a.end(), b.begin() + 6);
    }

    void runTest() override
    {
        beginTest("read captures live settings and all six voices, and changes none of them");
        MultiSnapshot saved;
        {
            Rig r; Watcher w; r.engine->addListener(&w);
            const auto multi = r.synth->liveMulti; const auto voices = r.synth->liveVoices;
            expectEquals(r.engine->readMulti(), juce::String());
            expect(r.engine->readMulti().isNotEmpty(), "busy");
            expect(!r.engine->selectVoice(1), "busy");
            expect(r.runUntilIdle());
            expectEquals(w.error, juce::String());
            saved = r.engine->getCurrentMulti();
            expect(saved.isValid());
            expect(saved.settings == multi);
            for (int v = 0; v < 6; ++v)
            {
                expect(sameSound(saved.voices[(size_t)v], voices[(size_t)v]));
                expectEquals(saved.voiceName(v), "LIVE" + juce::String(v + 1));
            }
            expect(r.synth->liveMulti == multi && r.synth->liveVoices == voices);
            expectEquals(r.synth->compares, 0, "must never hit COMPARE");
            expect(r.synth->selected.empty(), "back on the multi, as before");
            expectEquals(w.patches, 0, "the editor must not flicker through six voices");
        }

        beginTest("read puts the previously selected voice back");
        {
            Rig r;
            r.engine->selectVoice(3); expect(r.runUntilIdle());
            r.engine->readMulti();    expect(r.runUntilIdle());
            expect(r.synth->selected == std::set<int> { 3 });
            expectEquals(r.engine->getActiveVoice(), 3);
            expectEquals(r.synth->compares, 0);
        }

        beginTest("load restores everything, whatever the synth held or had selected");
        for (int start = -1; start < 6; start += 3)
        {
            Rig r;
            if (start >= 0) { r.engine->selectVoice(start); expect(r.runUntilIdle()); }
            for (auto& v : r.synth->liveVoices) v = makePatch("OTHER", 60);
            r.synth->liveMulti.fill(9);
            expectEquals(r.engine->loadMulti(saved), juce::String());
            expect(r.runUntilIdle());
            expect(r.synth->liveMulti == saved.settings);
            for (int v = 0; v < 6; ++v)
                expect(sameSound(r.synth->liveVoices[(size_t)v], saved.voices[(size_t)v]), "voice " + juce::String(v + 1));
            expectEquals(r.synth->compares, 0);
            expectEquals(r.engine->getActiveVoice(), 0);
            expectEquals((int)r.synth->multis.size(), 1, "only multi 99 is written");
            for (const auto& s : r.synth->singles) expect(s.first == 0 || s.first == 99);
        }

        beginTest("no reply: the read fails cleanly");
        {
            Rig r; Watcher w; r.engine->addListener(&w);
            r.synth->mute = true;
            r.engine->setVoiceReadTimeoutForTest(700);
            r.engine->readMulti();
            expect(r.runUntilIdle());
            expect(w.error.contains("multi settings"), w.error);
            expect(!r.engine->getCurrentMulti().isValid());
        }

        beginTest("settings decode as seen on the hardware");
        {
            juce::MemoryBlock mb;
            mb.loadFromHexString("1002010163060005000400030002000100190032002800"
                                 "1e0014000a00010002000300040005000600000000000000000000000000"
                                 "0000000009000a000b000c000d000e00"
                                 "000000000000000000000000000000000000000000000000000000000000000000000000"
                                 "58004c00540045005300540020002000");
            MultiSnapshot s;
            expectEquals((int)mb.getSize(), 121);
            expect(s.readSettings(static_cast<const uint8_t*>(mb.getData()), (int)mb.getSize()));
            expectEquals(s.volume(0), 25);    expectEquals(s.volume(5), 10);
            expectEquals(s.transpose(0), 6);  expectEquals(s.transpose(5), 1);
            expectEquals(s.pan(0), juce::String("LF2")); expectEquals(s.pan(5), juce::String("RIGHT"));
            expectEquals(s.source(0), juce::String("CH 1")); expectEquals(s.source(5), juce::String("CH 6"));
            const auto msg = s.settingsMessage(2, 99);
            expectEquals((int)msg.size(), 123);
            expect(std::memcmp(msg.data() + 1, mb.getData(), mb.getSize()) == 0);
        }

        beginTest("library: save, reload, rename, and refuse damaged files");
        {
            auto dir = juce::File::createTempFile("multis");
            MultiLibrary lib(dir);
            expect(lib.save("Evolving Sequence", saved));
            MultiSnapshot back;
            expect(lib.load("Evolving Sequence", back));
            expect(back.settings == saved.settings && back.voices == saved.voices);
            expect(lib.save("Second", saved));
            expect(!lib.rename("Second", "Evolving Sequence"), "never overwrite by renaming");
            expect(lib.rename("Second", "Third"));
            expect(lib.names() == juce::StringArray({ "Evolving Sequence", "Third" }));
            auto f = lib.fileFor("Third");
            f.replaceWithText(f.loadFileAsString().replaceSection(400, 60, {}));
            expect(!lib.load("Third", back));
            dir.deleteRecursively();
        }
    }
};

static MultiTransferTest multiTransferTest;
