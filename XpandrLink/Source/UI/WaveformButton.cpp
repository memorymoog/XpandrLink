#include "WaveformButton.h"
#include "HardwareComponents.h"
#include "ThemeData.h"

WaveformButton* WaveformButton::makeWlistButton(const juce::String& label)
{
    auto* b = new WaveformButton(label);
    b->useWlistStyle = true;
    b->getProperties().set("isLed", true);
    return b;
}

WaveformButton* WaveformButton::makeP2Button(const juce::String& label)
{
    auto* b = new WaveformButton(label);
    b->useP2Style = true;
    return b;
}


void WaveformButton::paintButton(juce::Graphics& g, bool, bool)
{
    auto theme = ThemeData::getHardwareTheme();
    auto bounds = getLocalBounds().toFloat();

    if (useP2Style)
    {
        auto lbl = getName().toUpperCase();
        // "alwaysActive" radios (Single/Multi) always show a selection — render lit.
        bool always = getProperties().contains("alwaysActive");
        bool on = (always || getToggleState()) && isEnabled();
        // LED on the left (same 9px circle as WLIST)
        float ledD = 9.0f;
        float ledX = bounds.getX() + 2.0f;
        float ledY = bounds.getCentreY() - ledD * 0.5f;
        if (on) {
            g.setColour(theme.ledOn);
            g.fillEllipse(ledX, ledY, ledD, ledD);
            g.setColour(theme.ledOn.withAlpha(0.28f));
            g.fillEllipse(ledX - 2.0f, ledY - 2.0f, ledD + 4.0f, ledD + 4.0f);
        } else {
            g.setColour(theme.ledOff);
            g.fillEllipse(ledX, ledY, ledD, ledD);
        }
        // VFD box offset right of LED
        auto vfdBox = bounds.withTrimmedLeft(ledD + 5.0f).reduced(0, 1);
        g.setColour(theme.vfdBackground);
        g.fillRect(vfdBox);
        g.setColour(theme.vfdBorder);
        g.drawRect(vfdBox, 1.0f);
        // Text and underscore in separate bands (prevents glyph overlap: FREE→EBEE etc.)
        auto textArea  = vfdBox.withTrimmedBottom(3.0f);
        g.setColour(on ? theme.textValue : theme.vfdDim);
        float fs = 11.0f;
        auto fnt = ThemeData::getVfdFont(fs);
        while (fs > 7.5f && fontStringWidth(fnt, lbl) > (float)textArea.getWidth()) {
            fs -= 0.5f;
            fnt = ThemeData::getVfdFont(fs);
        }
        g.setFont(fnt);
        g.drawText(lbl, textArea.toNearestInt(), juce::Justification::centred);
        if (on) {
            auto underArea = vfdBox.withTrimmedTop(vfdBox.getHeight() * 0.60f)
                                   .withTrimmedBottom(2.0f);
            g.setColour(theme.textValue);
            const float uw = juce::jmin(underArea.getWidth() - 6.0f, fontStringWidth(fnt, lbl));
            g.fillRect(juce::Rectangle<float>(uw, 1.5f)
                           .withCentre({ underArea.getCentreX(), underArea.getBottom() - 2.0f }));
        }
        return;
    }

    // WLIST: 9×9 LED + VFD box behind text + underscore when active
    float ledD = 9.0f;
    float ledX = bounds.getX() + 2.0f;
    float ledY = bounds.getCentreY() - ledD * 0.5f;
    if (getToggleState()) {
        g.setColour(theme.ledOn);
        g.fillEllipse(ledX, ledY, ledD, ledD);
        g.setColour(theme.ledOn.withAlpha(0.28f));
        g.fillEllipse(ledX - 2.0f, ledY - 2.0f, ledD + 4.0f, ledD + 4.0f);
    } else {
        g.setColour(theme.ledOff);
        g.fillEllipse(ledX, ledY, ledD, ledD);
    }
    // VFD background box behind text
    auto vfdR = bounds.withTrimmedLeft(ledD + 5.0f).reduced(0, 1);
    g.setColour(theme.vfdBackground);
    g.fillRect(vfdR);
    g.setColour(theme.vfdBorder);
    g.drawRect(vfdR, 1.0f);

    bool alwaysActive = getProperties().contains("alwaysActive");
    bool on = alwaysActive || getToggleState();
    g.setColour(on ? theme.textValue : theme.vfdDim);
    auto textArea = vfdR.withTrimmedBottom(3.0f);
    float fs = 11.0f;
    auto fnt = ThemeData::getVfdFont(fs);
    while (fs > 7.5f && fontStringWidth(fnt, getName()) > (float)textArea.getWidth()) {
        fs -= 0.5f;
        fnt = ThemeData::getVfdFont(fs);
    }
    g.setFont(fnt);
    g.drawText(getName(), textArea.toNearestInt(), juce::Justification::centred);
    if (on) {
        // Active marker: a bar under the text, clearly inside the box.
        auto underArea = vfdR.withTrimmedTop(vfdR.getHeight() * 0.60f)
                             .withTrimmedBottom(2.0f);
        g.setColour(theme.textValue);
        const float uw = juce::jmin(underArea.getWidth() - 6.0f, fontStringWidth(fnt, getName()));
        g.fillRect(juce::Rectangle<float>(uw, 1.5f)
                       .withCentre({ underArea.getCentreX(), underArea.getBottom() - 2.0f }));
    }

    if (!isEnabled())
    {
        g.setColour(juce::Colour(0x88000000));
        g.fillRect(getLocalBounds());
    }
}
