#pragma once
#include <JuceHeader.h>
#include <array>
#include "../Engine/ModulationBridge.h"
#include "ThemeData.h"

// Read-only monitor of the 20 modulation lanes. Bars show the value last SENT to the synth;
// the dot flashes on each transmission. There is nothing to click: modulation is assigned in
// the DAW and routed inside each voice's own mod matrix.
class ModulationBridgePanel : public juce::Component, private juce::Timer
{
public:
    explicit ModulationBridgePanel(ModulationBridge& b) : bridge_(b) { setInterceptsMouseClicks(false, false); }

    void visibilityChanged() override { if (isVisible()) startTimerHz(30); else stopTimer(); }

    void paint(juce::Graphics& g) override
    {
        const auto& theme = ThemeData::getHardwareTheme();
        g.setColour(theme.moduleBackground);
        g.fillRect(getLocalBounds());

        auto area = getLocalBounds().reduced(10, 0);
        auto header = area.removeFromTop(24);
        g.setColour(theme.headerBand);
        g.fillRect(header);
        g.setColour(theme.textLabel);
        g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        g.drawText("MODULATION BRIDGE", header.withTrimmedLeft(10), juce::Justification::centredLeft);

        area.removeFromTop(8);
        const int colW = area.getWidth() / 7;
        for (int col = 0; col < 7; ++col)
        {
            auto c = area.removeFromLeft(colW).reduced(8, 0);
            const bool global = col == 6;
            g.setColour(theme.textHeader);
            g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
            auto title = c.removeFromTop(20);
            g.drawText(global ? juce::String("GLOBAL") : "VOICE " + juce::String(col + 1),
                       title, juce::Justification::centredLeft);
            g.setColour(theme.textLabel.withAlpha(0.6f));
            g.setFont(juce::Font(juce::FontOptions(10.0f)));
            g.drawText("CH " + juce::String(global ? ModulationBridge::kBasicChannel : col + 1),
                       title, juce::Justification::centredRight);

            const int first = global ? 18 : col * 3, count = global ? 2 : 3;
            for (int i = 0; i < count; ++i) paintLane(g, theme, c.removeFromTop(36), first + i);
        }
    }

private:
    void paintLane(juce::Graphics& g, const ThemeData& theme, juce::Rectangle<int> r, int lane) const
    {
        const bool  live  = bridge_.hasSent(lane);
        const float value = live ? bridge_.sentValue(lane) : ModulationBridge::defaultValue(lane);
        const bool  bi    = ModulationBridge::isBipolar(lane);
        const auto  src   = ModulationBridge::sourceOf(lane);

        auto top = r.removeFromTop(18);
        auto dot = top.removeFromLeft(12).toFloat().withSizeKeepingCentre(6.0f, 6.0f);
        g.setColour(flash_[(size_t)lane] > 0 ? juce::Colour(0xff00fc2e) : juce::Colour(0xff0a3a14));
        g.fillEllipse(dot);
        g.setColour(theme.textLabel);
        g.setFont(juce::Font(juce::FontOptions(11.0f)));
        g.drawText(ModulationBridge::sourceName(src), top, juce::Justification::centredLeft);
        g.setColour(theme.textLabel.withAlpha(0.5f));
        g.setFont(juce::Font(juce::FontOptions(10.0f)));
        g.drawText(ModulationBridge::controllerName(bridge_.getController(src)),
                   top.withTrimmedLeft(34), juce::Justification::centredLeft);

        const int shown = bi ? juce::roundToInt(value * 200.0f - 100.0f) : juce::roundToInt(value * 100.0f);
        g.setColour(live ? theme.textValue : theme.vfdDim);
        g.setFont(ThemeData::getVfdFont(9.0f));
        g.drawText((bi && shown > 0 ? "+" : "") + juce::String(shown), top, juce::Justification::centredRight);

        auto bar = r.removeFromTop(8).toFloat();
        g.setColour(theme.vfdBackground);
        g.fillRect(bar);
        g.setColour(theme.vfdBorder);
        g.drawRect(bar, 1.0f);
        const auto  inner = bar.reduced(1.0f);
        const float x  = inner.getX() + inner.getWidth() * value;
        const float x0 = bi ? inner.getCentreX() : inner.getX();
        g.setColour(live ? theme.knobIndicatorActive : theme.vfdDim.withAlpha(0.5f));
        g.fillRect(juce::Rectangle<float>::leftTopRightBottom(juce::jmin(x0, x), inner.getY(),
                                                              juce::jmax(x0, x), inner.getBottom()));
        if (bi) { g.setColour(theme.textLabel.withAlpha(0.6f)); g.fillRect(x0 - 0.5f, bar.getY(), 1.0f, bar.getHeight()); }
    }

    void timerCallback() override
    {
        bool changed = false;
        for (int i = 0; i < ModulationBridge::kNumLanes; ++i)
        {
            auto& f = flash_[(size_t)i];
            const auto n = bridge_.sendCount(i);
            if (n != seen_[(size_t)i]) { seen_[(size_t)i] = n; f = 4; changed = true; }
            else if (f > 0 && --f == 0) changed = true;
        }
        if (changed) repaint();
    }

    ModulationBridge& bridge_;
    std::array<unsigned, ModulationBridge::kNumLanes> seen_ {};
    std::array<int, ModulationBridge::kNumLanes>      flash_ {};
};
