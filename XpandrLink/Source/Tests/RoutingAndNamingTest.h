/*
  RoutingAndNamingTest.h
  Covers: every hardware modulation destination is reachable by clicking its control,
  routings can be started from an empty matrix row, and Save As never proposes a name
  that would overwrite an existing patch.
*/
#pragma once
#include <JuceHeader.h>
#include "../UI/ModAssignmentLogic.h"
#include "../UI/FullModMatrixPanel.h"
#include "../UI/ModSummaryPanel.h"
#include "../Data/PatchLibrary.h"

class RoutingAndNamingTest : public juce::UnitTest
{
public:
    RoutingAndNamingTest() : juce::UnitTest("Routing and naming", "ModMatrix") {}

    void runTest() override
    {
        beginTest("all 47 destinations map to a control, and the names agree");
        {
            expectEquals(ModDestinations.size(), 47);
            const juce::StringArray stage { "Dly", "Atk", "Dcy", "Rel", "Amp" };
            const juce::StringArray param { "Delay", "Atk", "Dec", "Rel.", "Amp" };
            for (int d = 0; d < ModDestinations.size(); ++d)
            {
                const int pid = ModAssignmentLogic::getParamIDForDestination(d);
                expect(pid >= 0, "no control for " + ModDestinations[d]);
                expectEquals(ModAssignmentLogic::getDestinationIDForParam(pid), d);
                if (d < 20 || d > 44) continue;
                for (const auto& p : XpanderParams)
                    if (p.id == pid)
                    {
                        expectEquals(p.group, "ENV " + juce::String((d - 20) / 5 + 1));
                        expectEquals(p.name, param[(d - 20) % 5]);
                        expect(ModDestinations[d].endsWith(stage[(d - 20) % 5]));
                    }
            }
            expectEquals(ModAssignmentLogic::getDestinationIDForParam(133), -1,
                         "envelope sustain is not a hardware destination");
        }

        beginTest("summary panel names the exact envelope stage");
        {
            ModSummaryPanel p;
            p.setCurrentDestination(22);
            expectEquals(p.getCurrentDestinationName(), juce::String("Env1 Dcy"));
        }

        beginTest("a draft routing fires once, only when both ends are chosen");
        {
            for (bool destFirst : { false, true })
            {
                FullModMatrixPanel panel;
                int calls = 0, src = -1, dst = -1;
                panel.onNewRouteRequested = [&](int s, int d) { ++calls; src = s; dst = d; };
                std::array<uint8_t, 60> before{}, during{};
                panel.getCurrentModBytes(before);
                if (destFirst) panel.setDraftDestination(22); else panel.setDraftSource(19);
                panel.getCurrentModBytes(during);
                expectEquals(calls, 0);
                expect(before == during, "a draft must never be saved into the patch");
                if (destFirst) panel.setDraftSource(19); else panel.setDraftDestination(22);
                expectEquals(calls, 1);
                expectEquals(src, 19);
                expectEquals(dst, 22);
                expectEquals(panel.getDraftSource(), -1);
                expectEquals(panel.getDraftDestination(), -1);
            }
        }

        beginTest("active counts used by the 20-slot and 6-per-destination limits");
        {
            FullModMatrixPanel panel;
            panel.addEntry(19, 22, 10, 0);
            panel.addEntry(20, 22, 10, 1);
            panel.addEntry(19, 6, 10, 0);
            expectEquals(panel.getNumActive(), 3);
            expectEquals(panel.getNumActiveForDest(22), 2);
            expect(panel.hasEntry(20, 22));
            expect(!panel.hasEntry(20, 6));
        }

        beginTest("Save As suggestions stay within 8 characters and never collide");
        {
            juce::StringArray taken { "PUBRAZZ1", "BASS" };
            auto isTaken = [&](const juce::String& n) { return taken.contains(n); };
            expectEquals(PatchLibrary::makeUniqueName("PUBRAZZ1", isTaken), juce::String("PUBRAZ 2"));
            expectEquals(PatchLibrary::makeUniqueName("bass", isTaken), juce::String("BASS 2"));
            expectEquals(PatchLibrary::makeUniqueName("LEAD", isTaken), juce::String("LEAD"));
            for (int i = 0; i < 120; ++i)
            {
                auto n = PatchLibrary::makeUniqueName("PUBRAZZ1", isTaken);
                expect(!taken.contains(n) && n.length() <= 8, n);
                taken.add(n);
            }
            expectEquals(PatchLibrary::normaliseName("  pubrazz1 two "), juce::String("PUBRAZZ1"));
        }
    }
};

static RoutingAndNamingTest routingAndNamingTest;
