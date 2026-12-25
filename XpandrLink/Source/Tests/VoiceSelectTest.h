/*
  VoiceSelectTest.h
  Covers MidiEngine::selectVoice: the exact hardware-verified byte sequence, completion when
  the dump arrives, failure when it doesn't, following the front panel, and the guarantee
  that working on one voice doesn't silence the others.
*/
#pragma once
#include <JuceHeader.h>
#include "MockMidiBackend.h"
#include "../Engine/MidiEngine.h"

class VoiceSelectTest : public juce::UnitTest
{
public:
    VoiceSelectTest() : juce::UnitTest("Voice select", "MidiEngine") {}

    struct Rig
    {
        MockMidiBackend* mock;
        std::unique_ptr<MidiEngine> engine;
        Rig()
        {
            auto m = std::make_unique<MockMidiBackend>();
            mock = m.get();
            engine = std::make_unique<MidiEngine>(std::move(m));
            engine->setMidiOutput("Fake Synth");
        }
        void run(int ms)
        {
            for (int t = 0; t < ms; t += 10) { engine->drainSendQueueForTest(); juce::Thread::sleep(10); }
            engine->drainSendQueueForTest();
        }
        void receive(std::vector<uint8_t> body)
        {
            engine->processIncomingMessageForTest(nullptr,
                juce::MidiMessage::createSysExMessage(body.data(), (int)body.size()));
        }
        void receiveDump(int prog = 99)
        {
            std::vector<uint8_t> d(397, 0);
            d[0] = 0x10; d[1] = 0x02; d[2] = 0x01; d[4] = (uint8_t)prog;
            receive(d);
        }
        juce::String sent(size_t i) const
        {
            const auto& m = mock->sentMessages[i];
            return juce::String::toHexString(m.getSysExData(), m.getSysExDataSize());
        }
    };

    struct Watcher : MidiEngine::Listener
    {
        int changes = 0, failures = 0;
        void onMidiActivity(bool) override {}
        void onPatchReceived(const std::vector<uint8_t>&, int) override {}
        void onParameterChangedFromHardware(int, int, int, bool, bool) override {}
        void onStatusUpdate(const juce::String&) override {}
        void onVoiceStateChanged(bool failed) override { ++changes; failures += failed ? 1 : 0; }
    };

    void runTest() override
    {
        beginTest("sends clear, select, store, request, exactly as verified on the hardware");
        {
            const char* select[] = { "04 00", "08 00", "10 00", "20 00", "40 00", "00 01" };
            for (int v = 0; v < 6; ++v)
            {
                Rig r;
                expect(r.engine->selectVoice(v));
                expect(!r.engine->selectVoice(0), "a second select must wait for the first");
                r.run(750);
                expectEquals((int)r.mock->sentMessages.size(), 5);
                if (r.mock->sentMessages.size() != 5) continue;
                expectEquals(r.sent(0), "10 02 0d " + juce::String(select[v]));   // never MULTI first: COMPARE
                expectEquals(r.sent(1), juce::String("10 02 0d 02 00"));
                expectEquals(r.sent(2), "10 02 0d " + juce::String(select[v]));
                expectEquals(r.sent(3), juce::String("10 02 07 63"));
                expectEquals(r.sent(4), juce::String("10 02 00 00 63"));
                expectEquals(r.engine->getReadingVoice(), v);
                expectEquals(r.engine->getActiveVoice(), -1);
                r.receiveDump();
                expectEquals(r.engine->getReadingVoice(), -1);
                expectEquals(r.engine->getActiveVoice(), v);
            }
        }

        beginTest("a dump of another slot does not complete the read");
        {
            Rig r;
            r.engine->selectVoice(2);
            r.receiveDump(5);
            expectEquals(r.engine->getReadingVoice(), 2);
            expectEquals(r.engine->getActiveVoice(), -1);
        }

        beginTest("no answer: the read fails and no voice is left active");
        {
            Rig r; Watcher w; r.engine->addListener(&w);
            r.engine->setVoiceReadTimeoutForTest(50);
            r.engine->selectVoice(1);
            r.run(120);
            expectEquals(w.failures, 1);
            expect(!r.engine->isVoiceMode());
        }

        beginTest("no MIDI output: nothing happens");
        {
            MidiEngine e{ std::make_unique<MockMidiBackend>() };
            expect(!e.selectVoice(0));
            expect(!e.isVoiceMode());
        }

        beginTest("the first edit after a voice change re-sends its page");
        {
            Rig r;
            r.engine->sendParameterToSynth(0x22, 0, 10);
            r.run(250);
            r.engine->selectVoice(2); r.run(750); r.receiveDump();
            r.mock->sentMessages.clear();
            r.engine->sendParameterToSynth(0x22, 0, 20);
            r.run(250);
            expect(!r.mock->sentMessages.empty());
            expect(r.sent(0).startsWith("10 02 0b 22"), r.sent(0));
        }

        beginTest("notes off touches only the selected voice's channel");
        {
            Rig r;
            r.engine->selectVoice(2); r.run(750); r.receiveDump();
            r.mock->sentMessages.clear();
            r.engine->sendAllNotesOff();
            expectEquals((int)r.mock->sentMessages.size(), 1);
            expectEquals(r.mock->sentMessages[0].getChannel(), 3);
        }

        beginTest("front-panel voice buttons are followed in Multi mode only");
        {
            Rig r;
            r.receive({ 0x10, 0x02, 0x0D, 0x10, 0x00 });          // voice 3, mode unknown
            r.run(500);
            expectEquals(r.engine->getReadingVoice(), -1);

            r.receive({ 0x10, 0x02, 0x0D, 0x02, 0x00 });          // MULTI
            r.receive({ 0x10, 0x02, 0x0D, 0x00, 0x01 });          // voice 6
            expectEquals(r.engine->getReadingVoice(), -1, "waits in case it is a chord");
            r.run(500);
            expectEquals(r.engine->getReadingVoice(), 5);
            r.run(750);
            r.receiveDump();
            expectEquals(r.engine->getActiveVoice(), 5);

            r.receive({ 0x10, 0x02, 0x0D, 0x10, 0x00 });          // voice 3 ...
            r.receive({ 0x10, 0x02, 0x0D, 0x18, 0x00 });          // ... plus voice 2
            r.run(500);
            expectEquals(r.engine->getReadingVoice(), -1, "a chord is the user's own multi-select");
            expectEquals(r.engine->getActiveVoice(), -1);

            r.receive({ 0x10, 0x02, 0x0D, 0x01, 0x00 });          // SINGLE
            r.receive({ 0x10, 0x02, 0x0D, 0x04, 0x00 });
            r.run(500);
            expectEquals(r.engine->getReadingVoice(), -1);
        }
    }
};

static VoiceSelectTest voiceSelectTest;
