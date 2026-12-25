#pragma once
#include <JuceHeader.h>
#include <set>
#include "../Engine/ModulationBridge.h"

class ModulationBridgeTest : public juce::UnitTest
{
public:
    ModulationBridgeTest() : juce::UnitTest("Modulation bridge", "MidiEngine") {}

    void runTest() override
    {
        using B = ModulationBridge;
        std::vector<juce::MidiMessage> out;
        bool open = true;
        auto make = [&] { out.clear(); open = true;
            return std::make_unique<B>([&](const juce::MidiMessage& m) { if (open) out.push_back(m); return open; }); };

        beginTest("20 lanes with permanent, unique IDs");
        {
            std::set<juce::String> ids;
            for (int i = 0; i < B::kNumLanes; ++i) ids.insert(B::laneId(i));
            expectEquals((int)ids.size(), 20);
            expectEquals(B::laneId(0),  juce::String("lane_v1_lev1"));
            expectEquals(B::laneId(17), juce::String("lane_v6_press"));
            expectEquals(B::laneId(18), juce::String("lane_global_lev2"));
            expectEquals(B::laneName(19), juce::String("Global Ped2"));
        }

        beginTest("each lane sends its own message on its own channel");
        {
            for (int i = 0; i < B::kNumLanes; ++i)
            {
                auto b = make();
                b->setTarget(i, 1.0f);
                b->tick();
                expectEquals((int)out.size(), 1);
                const auto& m = out[0];
                expectEquals(m.getChannel(), i < 18 ? i / 3 + 1 : 1);
                switch (B::sourceOf(i))
                {
                    case B::Lev1:  expect(m.isPitchWheel()); expectEquals(m.getPitchWheelValue(), 255 << 6); break;
                    case B::Ped1:  expect(m.isControllerOfType(4));  expectEquals(m.getControllerValue(), 127); break;
                    case B::Press: expect(m.isChannelPressure());    expectEquals(m.getChannelPressureValue(), 127); break;
                    case B::Lev2:  expect(m.isControllerOfType(1));  break;
                    case B::Ped2:  expect(m.isControllerOfType(64)); break;
                    default: break;
                }
            }
        }

        beginTest("silent until touched, and never repeats a value");
        {
            auto b = make();
            for (int i = 0; i < 10; ++i) b->tick();
            expect(out.empty());
            b->setTarget(1, 0.5f);
            for (int i = 0; i < 10; ++i) b->tick();
            expectEquals((int)out.size(), 1);
            b->setTarget(1, 0.0f);          // back to rest must be sent
            b->tick();
            expectEquals((int)out.size(), 2);
            expectEquals(out[1].getControllerValue(), 0);
        }

        beginTest("Lev1 at rest is exactly centred");
        {
            auto b = make();
            b->setTarget(0, 0.9f); b->tick();
            b->setTarget(0, 0.5f); b->tick();
            expectEquals(out.back().getPitchWheelValue(), 8192);
        }

        beginTest("rate limit, newest value wins, and no lane is starved");
        {
            auto b = make();
            std::array<int, 17> perChannel {};
            for (int t = 1; t <= 100; ++t)
            {
                for (int i = 0; i < B::kNumLanes; ++i)
                {
                    b->setTarget(i, 0.123f);                       // superseded before the tick
                    b->setTarget(i, (float)(t % 100) / 100.0f);
                }
                const auto before = out.size();
                b->tick();
                expect(out.size() - before <= (size_t)B::kMaxMessagesPerTick);
            }
            for (int i = 0; i < B::kNumLanes; ++i)
                expect(b->sendCount(i) >= 27u, B::laneName(i) + " sent " + juce::String((int)b->sendCount(i)));
        }

        beginTest("a closed port keeps the value pending");
        {
            auto b = make();
            open = false;
            b->setTarget(2, 0.7f); b->tick();
            expect(!b->hasSent(2));
            open = true;
            b->tick();
            expectEquals((int)out.size(), 1);
        }

        beginTest("controller assignment");
        {
            auto b = make();
            b->setController(B::Ped1, 11);
            b->setController(B::Ped1, 125);   // channel-mode numbers are refused
            expectEquals(b->getController(B::Ped1), 11);
            b->setTarget(4, 1.0f); b->tick();
            expect(out[0].isControllerOfType(11));
            expectEquals(out[0].getChannel(), 2);
        }
    }
};

static ModulationBridgeTest modulationBridgeTest;
