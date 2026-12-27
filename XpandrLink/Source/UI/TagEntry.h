#pragma once
#include <JuceHeader.h>
#include "../Data/PatchLibrary.h"

// Tags typed separated by commas, plus a menu of the ones already in use so the same sound
// doesn't end up under "bass" and "basses". For use inside a dialog.
class TagEntry : public juce::Component
{
public:
    TagEntry(const juce::StringArray& initial, const std::map<juce::String, int>& known) : known_(known)
    {
        label_.setText("Tags, separated by commas:", juce::dontSendNotification);
        label_.setFont(juce::Font(juce::FontOptions(13.0f)));
        text_.setText(initial.joinIntoString(", "), juce::dontSendNotification);
        text_.setEscapeAndReturnKeysConsumed(false);   // so they press the dialog's buttons
        pick_.setButtonText("Pick...");
        pick_.setEnabled(!known_.empty());
        pick_.onClick = [this] { showMenu(); };
        addAndMakeVisible(label_);
        addAndMakeVisible(text_);
        addAndMakeVisible(pick_);
        setSize(340, 50);
    }

    juce::StringArray getTags() const { return PatchLibrary::parseTags(text_.getText()); }
    // Ready to type once the dialog is up.
    void focusSoon()
    {
        juce::Component::SafePointer<juce::TextEditor> ed(&text_);
        juce::Timer::callAfterDelay(100, [ed] { if (ed != nullptr) { ed->grabKeyboardFocus(); ed->moveCaretToEnd(); } });
    }
    void toggle(const juce::String& tag)
    {
        auto tags = getTags();
        if (tags.contains(tag, true)) tags.removeString(tag, true); else tags.add(tag);
        text_.setText(tags.joinIntoString(", "));
    }

    void resized() override
    {
        auto r = getLocalBounds();
        label_.setBounds(r.removeFromTop(22));
        pick_.setBounds(r.removeFromRight(64).reduced(0, 1));
        r.removeFromRight(6);
        text_.setBounds(r);
    }

private:
    void showMenu()
    {
        const auto current = getTags();
        juce::PopupMenu menu;
        juce::Component::SafePointer<TagEntry> safe(this);
        for (const auto& [tag, count] : known_)
        {
            juce::ignoreUnused(count);
            menu.addItem(tag, true, current.contains(tag, true),
                         [safe, name = tag] { if (safe != nullptr) safe->toggle(name); });
        }
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(pick_));
    }

    std::map<juce::String, int> known_;
    juce::Label      label_;
    juce::TextEditor text_;
    juce::TextButton pick_;
};
