#pragma once
#include <JuceHeader.h>
#include <functional>
#include "../Data/MultiLibrary.h"
#include "../Engine/MidiEngine.h"
#include "HardwareButtonLookAndFeel.h"
#include "ModAssignmentLogic.h"
#include "ThemeData.h"

// Multi presets: the library on the left, what's inside the selected one on the right.
class MultiPanel : public juce::Component, private juce::ListBoxModel
{
public:
    MultiPanel(MidiEngine& engine, ModAssignmentLogic& state) : engine_(engine), state_(state)
    {
        const auto& theme = ThemeData::getHardwareTheme();
        list_.setModel(this);
        list_.setRowHeight(20);
        list_.setColour(juce::ListBox::backgroundColourId, theme.vfdBackground);
        list_.setColour(juce::ListBox::outlineColourId, theme.vfdBorder);
        list_.setOutlineThickness(1);
        addAndMakeVisible(list_);

        auto add = [this](juce::TextButton& b, const char* tip, std::function<void()> f) {
            b.setTooltip(tip);
            b.setLookAndFeel(&laf_);
            b.onClick = std::move(f);
            addAndMakeVisible(b);
        };
        add(load_,   "Send the selected multi to the synth, replacing all six voices", [this] { loadSelected(); });
        add(saveAs_, "Read everything from the synth and save it as a new multi",      [this] { askName("Save Multi As", suggestName(), [this](juce::String n) { captureTo(n); }); });
        add(save_,   "Read everything from the synth into the selected multi",         [this] { saveOver(); });
        add(rename_, "Rename the selected multi", [this] { renameSelected(); });
        add(delete_, "Move the selected multi to the recycle bin", [this] { deleteSelected(); });
        add(read_,   "Read everything from the synth into this DAW project", [this] { captureTo({}); });
        add(send_,   "Send the multi stored in this DAW project to the synth", [this] { sendProject(); });
        refresh();
    }

    ~MultiPanel() override
    {
        for (auto* b : { &load_, &saveAs_, &save_, &rename_, &delete_, &read_, &send_ }) b->setLookAndFeel(nullptr);
    }

    void refresh()
    {
        const auto keep = selectedName();
        names_ = library_.names();
        list_.updateContent();
        select(keep);
        updateButtons();
        repaint();
    }

    // Message thread, from the engine listener.
    void multiFinished(const juce::String& error)
    {
        const auto finished = std::move(onReadDone_);
        onReadDone_ = nullptr;
        if (error.isNotEmpty()) alert("Multi", error);
        else if (finished)      finished();
        updateButtons();
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        const auto& theme = ThemeData::getHardwareTheme();
        g.setColour(theme.moduleBackground);
        g.fillRect(getLocalBounds());
        auto header = getLocalBounds().reduced(10, 0).removeFromTop(24);
        g.setColour(theme.headerBand);
        g.fillRect(header);
        g.setColour(theme.textLabel);
        g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        g.drawText("MULTI", header.withTrimmedLeft(10), juce::Justification::centredLeft);

        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.drawText("STORED IN THIS PROJECT", projectArea_.withHeight(18), juce::Justification::centredLeft);
        g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));

        const bool fromFile = shown_.isValid();
        const auto multi    = fromFile ? shown_ : engine_.getCurrentMulti();

        auto t = tableArea_;
        auto title = t.removeFromTop(18);
        g.setColour(theme.textHeader);
        g.drawText(fromFile ? selectedName() : projectLabel(), title, juce::Justification::centredLeft);
        if (!multi.isValid()) return;

        const int w[] = { 50, 130, 60, 60, 60, 90 };
        const char* cols[] = { "VOICE", "PATCH", "INPUT", "VOL", "PAN", "TRANSPOSE" };
        auto row = t.removeFromTop(16);
        g.setColour(theme.textLabel.withAlpha(0.7f));
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        for (int c = 0; c < 6; ++c) g.drawText(cols[c], row.removeFromLeft(w[c]), juce::Justification::centredLeft);

        g.setFont(ThemeData::getVfdFont(9.5f));
        for (int v = 0; v < MultiSnapshot::kNumVoices; ++v)
        {
            row = t.removeFromTop(18);
            if (v % 2 == 0) { g.setColour(theme.vfdBackground.withAlpha(0.6f)); g.fillRect(row); }
            const int tr = multi.transpose(v);
            const juce::String cells[] = { juce::String(v + 1), multi.voiceName(v), multi.source(v),
                                           juce::String(multi.volume(v)), multi.pan(v),
                                           (tr > 0 ? "+" : "") + juce::String(tr) };
            g.setColour(theme.textValue);
            for (int c = 0; c < 6; ++c)
                g.drawText(cells[c], row.removeFromLeft(w[c]).withTrimmedLeft(c == 0 ? 4 : 0),
                           juce::Justification::centredLeft);
        }
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(10, 0);
        a.removeFromTop(24 + 6);
        a.removeFromBottom(4);
        list_.setBounds(a.removeFromLeft(330));
        a.removeFromLeft(10);
        auto col = a.removeFromLeft(96);
        for (auto* b : { &load_, &saveAs_, &save_, &rename_, &delete_ })
        {
            b->setBounds(col.removeFromTop(25));
            col.removeFromTop(4);
        }
        a.removeFromLeft(24);
        tableArea_ = a.removeFromLeft(450);
        a.removeFromLeft(20);
        projectArea_ = a;
        auto p = a.removeFromLeft(140);
        p.removeFromTop(18);
        read_.setBounds(p.removeFromTop(28));
        p.removeFromTop(6);
        send_.setBounds(p.removeFromTop(28));
    }

private:
    // ---- ListBoxModel ----
    int getNumRows() override { return names_.size(); }
    void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected) override
    {
        const auto& theme = ThemeData::getHardwareTheme();
        if (selected) { g.setColour(theme.headerBand); g.fillRect(0, 0, w, h); }
        g.setColour(selected ? juce::Colours::white : theme.textValue);
        g.setFont(ThemeData::getVfdFont(9.5f));
        g.drawText(names_[row], 8, 0, w - 12, h, juce::Justification::centredLeft);
    }
    void selectedRowsChanged(int) override
    {
        shown_ = {};
        if (const auto n = selectedName(); n.isNotEmpty() && !library_.load(n, shown_))
            alert("Multi", "\"" + n + "\" is damaged or not a multi file.");
        updateButtons();
        repaint();
    }
    void backgroundClicked(const juce::MouseEvent&) override { list_.deselectAllRows(); }
    void listBoxItemDoubleClicked(int, const juce::MouseEvent&) override { loadSelected(); }

    // ---- Actions ----
    juce::String selectedName() const { return names_[list_.getSelectedRow()]; }
    void select(const juce::String& name)
    {
        const int i = names_.indexOf(name);
        if (i >= 0) { list_.selectRow(i); selectedRowsChanged(i); }
        else        { list_.deselectAllRows(); shown_ = {}; }
    }
    juce::String projectLabel() const
    {
        if (!engine_.getCurrentMulti().isValid()) return "Nothing read from the synth yet";
        return "In this project: " + (state_.currentMultiName.isEmpty() ? juce::String("(unnamed)")
                                                                        : state_.currentMultiName);
    }
    juce::String suggestName() const
    {
        const auto base = state_.currentMultiName.isEmpty() ? juce::String("New Multi") : state_.currentMultiName;
        if (!library_.exists(base)) return base;
        for (int n = 2;; ++n)
            if (const auto c = base + " " + juce::String(n); !library_.exists(c)) return c;
    }

    // Read the synth; then save under `name`, or only into the project if it is empty.
    void captureTo(const juce::String& name)
    {
        onReadDone_ = [this, name] {
            if (name.isEmpty()) { state_.currentMultiName = {}; list_.deselectAllRows(); shown_ = {}; return; }
            auto m = engine_.getCurrentMulti();
            m.setHardwareName(name);
            engine_.setCurrentMulti(m);
            state_.currentMultiName = name;
            if (!library_.save(name, m)) { alert("Multi", "Couldn't write \"" + name + "\" to the Multis folder."); return; }
            names_ = library_.names();
            list_.updateContent();
            select(name);
        };
        start(engine_.readMulti());
    }
    void saveOver()
    {
        const auto n = selectedName();
        if (n.isEmpty()) return;
        confirm("Replace Multi?", "Replace \"" + n + "\" with what's on the synth now?", "Replace",
                [this, n] { captureTo(n); });
    }
    void loadSelected()
    {
        if (!shown_.isValid()) return;
        const auto n = selectedName();
        onReadDone_ = [this, n] { state_.currentMultiName = n; };
        start(engine_.loadMulti(shown_));
    }
    void sendProject() { onReadDone_ = nullptr; start(engine_.loadMulti(engine_.getCurrentMulti())); }
    void start(const juce::String& error)
    {
        if (error.isNotEmpty()) { onReadDone_ = nullptr; alert("Multi", error); }
    }
    void renameSelected()
    {
        const auto n = selectedName();
        if (n.isEmpty()) return;
        askName("Rename Multi", n, [this, n](juce::String to) {
            if (to == n) return;
            if (!library_.rename(n, to)) { alert("Multi", "Couldn't rename \"" + n + "\"."); return; }
            if (state_.currentMultiName == n) state_.currentMultiName = to;
            names_ = library_.names();
            list_.updateContent();
            select(to);
        });
    }
    void deleteSelected()
    {
        const auto n = selectedName();
        if (n.isEmpty()) return;
        confirm("Delete Multi?", "Move \"" + n + "\" to the recycle bin?", "Delete", [this, n] {
            if (!library_.remove(n)) alert("Multi", "Couldn't delete \"" + n + "\".");
            refresh();
        });
    }

    // ---- Dialogs ----
    static void alert(const juce::String& title, const juce::String& text)
    {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, title, text);
    }
    void confirm(const juce::String& title, const juce::String& text, const juce::String& yes, std::function<void()> f)
    {
        juce::Component::SafePointer<MultiPanel> safe(this);
        juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::QuestionIcon, title, text, yes, "Cancel", this,
            juce::ModalCallbackFunction::create([safe, f](int r) { if (safe != nullptr && r != 0) f(); }));
    }
    void askName(const juce::String& title, const juce::String& suggested, std::function<void(juce::String)> f)
    {
        auto* w = new juce::AlertWindow(title, {}, juce::MessageBoxIconType::NoIcon, this);
        w->addTextEditor("name", suggested, "Name:");
        w->getTextEditor("name")->setInputRestrictions(40);
        w->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
        w->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        juce::Component::SafePointer<MultiPanel> safe(this);
        w->enterModalState(true, juce::ModalCallbackFunction::create([safe, w, title, suggested, f](int r) {
            const auto name = MultiLibrary::cleanName(w->getTextEditorContents("name"));
            if (safe == nullptr || r == 0 || name.isEmpty()) return;
            if (safe->library_.exists(name) && !(title.startsWith("Rename") && name == suggested))
                alert("Name in use", "There is already a multi called \"" + name + "\". Choose another name.");
            else
                f(name);
        }), true);
        // Ready to type over the suggestion.
        juce::Component::SafePointer<juce::TextEditor> ed(w->getTextEditor("name"));
        juce::Timer::callAfterDelay(100, [ed] { if (ed != nullptr) { ed->grabKeyboardFocus(); ed->selectAll(); } });
    }

    void updateButtons()
    {
        const bool sel = shown_.isValid();
        load_.setEnabled(sel);
        save_.setEnabled(sel);
        rename_.setEnabled(sel);
        delete_.setEnabled(selectedName().isNotEmpty());
        send_.setEnabled(engine_.getCurrentMulti().isValid());
    }

    MidiEngine& engine_;
    ModAssignmentLogic& state_;
    MultiLibrary library_;
    juce::StringArray names_;
    MultiSnapshot shown_;
    std::function<void()> onReadDone_;
    juce::Rectangle<int> tableArea_, projectArea_;
    HardwareButtonLookAndFeel laf_;
    juce::ListBox list_;
    juce::TextButton load_ {"LOAD"}, saveAs_ {"SAVE AS"}, save_ {"SAVE"}, rename_ {"RENAME"}, delete_ {"DELETE"},
                     read_ {"READ FROM SYNTH"}, send_ {"SEND TO SYNTH"};
};
