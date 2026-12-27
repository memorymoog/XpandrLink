#pragma once
#include <JuceHeader.h>
#include <functional>
#include "../Data/MultiLibrary.h"
#include "../Engine/MidiEngine.h"
#include "HardwareButtonLookAndFeel.h"
#include "ModAssignmentLogic.h"
#include "ThemeData.h"
#include "VfdDropdown.h"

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
        add(saveAs_, "Save this multi, with all six sounds, under a new name",      [this] { askName("Save Multi As", suggestName(), [this](juce::String n) { captureTo(n); }); });
        add(save_,   "Save this multi, with all six sounds, over the selected one",         [this] { saveOver(); });
        add(rename_, "Rename the selected multi", [this] { renameSelected(); });
        add(delete_, "Move the selected multi to the recycle bin", [this] { deleteSelected(); });
        add(read_,   "Read everything from the synth into this DAW project", [this] { captureTo({}); });
        add(send_,   "Send the multi stored in this DAW project to the synth", [this] { sendProject(); });

        for (int s = 0; s < MultiSnapshot::kNumEditable; ++s)
            for (int v = 0; v < MultiSnapshot::kNumVoices; ++v)
                if (s != MultiSnapshot::Pan)
                    setUpCell(cells_[(size_t)s][(size_t)v], (MultiSnapshot::Setting)s, v);

        juce::StringArray pans;
        for (int p = 0; p <= MultiSnapshot::kPanDirect; ++p) pans.add(MultiSnapshot::panName(p));
        for (int v = 0; v < MultiSnapshot::kNumVoices; ++v)
        {
            auto& c = pans_[(size_t)v];
            c.setItems(pans);
            c.showArrow = true;
            c.onChange = [this, v](int p) { engine_.setMultiSetting(MultiSnapshot::Pan, v, p); repaint(); };
            addChildComponent(c);
        }
        refresh();
    }

    ~MultiPanel() override
    {
        for (auto* b : { &load_, &saveAs_, &save_, &rename_, &delete_, &read_, &send_ }) b->setLookAndFeel(nullptr);
    }

    // A row was clicked: select that voice, and offer other patches if it was the patch name.
    std::function<void(int voice, bool choosePatch)> onVoiceClicked;
    // The multi being looked at is now loading; the same applies once it is on the synth.
    std::function<void(int voice, bool choosePatch)> onLoadingForVoice;

    void refresh()
    {
        const auto keep = selectedName();
        names_ = library_.names();
        list_.updateContent();
        select(keep);
        updateView();
    }

    // The multi on show, its editable cells and the buttons, from current state.
    void updateView()
    {
        updateButtons();
        const bool edit = isEditable();
        const auto multi = engine_.getCurrentMulti();
        for (int s = 0; s < MultiSnapshot::kNumEditable; ++s)
            for (int v = 0; v < MultiSnapshot::kNumVoices; ++v)
            {
                if (s == MultiSnapshot::Pan)
                {
                    pans_[(size_t)v].setVisible(edit);
                    if (edit) pans_[(size_t)v].setSelectedIndex(multi.get(MultiSnapshot::Pan, v));
                    continue;
                }
                auto& c = cells_[(size_t)s][(size_t)v];
                c.setVisible(edit);
                if (edit && !c.isMouseButtonDown())
                    c.setValue(multi.get((MultiSnapshot::Setting)s, v), juce::dontSendNotification);
            }
        repaint();
    }

    // Message thread, from the engine listener.
    void multiFinished(const juce::String& error)
    {
        const auto finished = std::move(onReadDone_);
        onReadDone_ = nullptr;
        const bool saveAnyway = std::exchange(saveAnyway_, false);
        if (finished && (error.isEmpty() || saveAnyway)) finished();
        if (error.isNotEmpty())
            alert("Multi", saveAnyway ? "Saved. But the synth didn't answer, so any changes you made on its own "
                                        "panel to inputs, zones or detune are not included." : error);
        updateView();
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

        const bool current = showsCurrent();
        const auto multi   = current ? engine_.getCurrentMulti() : shown_;

        auto t = tableArea_;
        auto title = t.removeFromTop(18);
        g.setColour(theme.textHeader);
        g.drawText(titleText(current, multi), title, juce::Justification::centredLeft);
        if (!multi.isValid()) return;

        const auto& w = kColumns;
        const char* cols[] = { "VOICE", "PATCH", "INPUT", "VOL", "PAN", "TRANSPOSE" };
        auto row = t.removeFromTop(16);
        g.setColour(theme.textLabel.withAlpha(0.7f));
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        for (int c = 0; c < 6; ++c) g.drawText(cols[c], row.removeFromLeft(w[c]), juce::Justification::centredLeft);

        g.setFont(ThemeData::getVfdFont(9.5f));
        for (int v = 0; v < MultiSnapshot::kNumVoices; ++v)
        {
            row = t.removeFromTop(18);
            const bool active = current && v == engine_.getActiveVoice();
            if (active) { g.setColour(theme.headerBand.withAlpha(0.45f)); g.fillRect(row); }
            else if (v % 2 == 0) { g.setColour(theme.vfdBackground.withAlpha(0.6f)); g.fillRect(row); }
            const int tr = multi.transpose(v);
            const juce::String cells[] = { juce::String(v + 1), multi.voiceName(v), multi.source(v),
                                           juce::String(multi.volume(v)), multi.pan(v), signedText(tr) };
            {                // a drop-down, like the patch name at the top
                const auto cell = patchCell(v);
                g.setColour(theme.vfdBackground);
                g.fillRect(cell);
                g.setColour(v == hoverVoice_ ? theme.textLabel : theme.vfdBorder);
                g.drawRect(cell);
                const auto c = cell.toFloat().removeFromRight(14.0f).withSizeKeepingCentre(7.0f, 4.0f);
                juce::Path arrow;
                arrow.addTriangle(c.getTopLeft(), c.getTopRight(), { c.getCentreX(), c.getBottom() });
                g.setColour(theme.textLabel);
                g.fillPath(arrow);
            }
            g.setColour(theme.textValue);
            for (int c = 0; c < (isEditable() ? 3 : 6); ++c)
                g.drawText(cells[c], row.removeFromLeft(w[c]).withTrimmedLeft(c < 2 ? 4 : 0),
                           juce::Justification::centredLeft);
        }
    }

    void mouseMove(const juce::MouseEvent& e) override { setHover(rowAt(e.getPosition())); }
    void mouseExit(const juce::MouseEvent&) override   { setHover(-1); }
    // Patch names act on press, like the one at the top. On release the browser would already
    // have closed itself as "clicked outside", and be opened again.
    void mouseDown(const juce::MouseEvent& e) override
    {
        const int v = rowAt(e.getPosition());
        handledOnPress_ = v >= 0 && showsCurrent() && patchCell(v).contains(e.getPosition());
        if (handledOnPress_) clickRow(v, true);
    }
    void mouseUp(const juce::MouseEvent& e) override
    {
        if (handledOnPress_) return;
        const int v = rowAt(e.getPosition());
        if (v >= 0 && v == rowAt(e.getMouseDownPosition())) clickRow(v, patchCell(v).contains(e.getPosition()));
    }
    void clickRow(int v, bool choosePatch)
    {
        if (showsCurrent()) { if (onVoiceClicked) onVoiceClicked(v, choosePatch); return; }
        const auto n = selectedName();
        confirm("Load Multi?", "\"" + n + "\" isn't on the synth yet. Load it now?\n\n"
                               "This replaces all six voices, including anything you haven't saved.", "Load",
                [this, v, choosePatch] {
                    if (onLoadingForVoice) onLoadingForVoice(v, choosePatch);
                    loadSelected(v);
                });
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
        tableArea_ = a.removeFromLeft(480);
        a.removeFromLeft(20);
        projectArea_ = a;
        const MultiSnapshot::Setting order[] = { MultiSnapshot::Volume, MultiSnapshot::Pan, MultiSnapshot::Transpose };
        int x = tableArea_.getX() + kColumns[0] + kColumns[1] + kColumns[2];
        for (int c = 0; c < 3; ++c)
        {
            for (int v = 0; v < MultiSnapshot::kNumVoices; ++v)
            {
                auto& cell = order[c] == MultiSnapshot::Pan ? static_cast<juce::Component&>(pans_[(size_t)v])
                                                            : cells_[(size_t)order[c]][(size_t)v];
                cell.setBounds(x, tableArea_.getY() + 34 + 18 * v, kColumns[3 + c] - 8, 17);
            }
            x += kColumns[3 + c];
        }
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
        updateView();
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
    juce::Rectangle<int> patchCell(int v) const
    {
        return { tableArea_.getX() + kColumns[0], tableArea_.getY() + 34 + 18 * v, kColumns[1] - 8, 17 };
    }
    int rowAt(juce::Point<int> p) const
    {
        const int v = (p.y - tableArea_.getY() - 34) / 18;
        const bool shown = shown_.isValid() || engine_.getCurrentMulti().isValid();
        return shown && p.y >= tableArea_.getY() + 34 && v < MultiSnapshot::kNumVoices
               && p.x >= tableArea_.getX() && p.x < tableArea_.getRight() ? v : -1;
    }
    void setHover(int v)
    {
        if (v == hoverVoice_) return;
        hoverVoice_ = v;
        setMouseCursor(v >= 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
        repaint();
    }

    // The table shows the current multi (what the synth plays, or what the project stores),
    // unless a different one is picked in the list to look at.
    bool showsCurrent() const
    {
        return !shown_.isValid() || (engine_.isMultiLive() && selectedName() == state_.currentMultiName);
    }
    bool isEditable() const { return engine_.isMultiLive() && showsCurrent(); }

    juce::String titleText(bool current, const MultiSnapshot& multi) const
    {
        if (!current) return selectedName() + "   -   LOAD to play and edit";
        if (!multi.isValid()) return "Nothing read from the synth yet";
        const auto name = state_.currentMultiName.isEmpty() ? juce::String("Unnamed") : state_.currentMultiName;
        if (!engine_.isMultiLive()) return name + "   -   SEND TO SYNTH to play and edit";
        const bool edited = shown_.isValid() && !shown_.sameAs(multi);
        return name + "   -   on the synth" + (edited ? ", not saved" : "");
    }
    static juce::String signedText(int n) { return (n > 0 ? "+" : "") + juce::String(n); }

    // Drag to change, double-click to type.
    void setUpCell(juce::Slider& c, MultiSnapshot::Setting s, int voice)
    {
        const auto& theme = ThemeData::getHardwareTheme();
        c.setSliderStyle(juce::Slider::LinearBar);
        c.setSliderSnapsToMousePosition(false);
        c.setScrollWheelEnabled(false);
        c.setColour(juce::Slider::trackColourId, theme.headerBand.withAlpha(0.55f));
        c.setColour(juce::Slider::backgroundColourId, theme.vfdBackground);
        c.setColour(juce::Slider::textBoxTextColourId, theme.textValue);
        c.setColour(juce::Slider::textBoxOutlineColourId, theme.vfdBorder);
        if (s == MultiSnapshot::Transpose)
        {
            c.setRange(-24, 24, 1);
            c.textFromValueFunction = [](double d) { return signedText((int)d); };
        }
        else c.setRange(0, 63, 1);
        c.updateText();
        c.onValueChange = [this, &c, s, voice] { engine_.setMultiSetting(s, voice, (int)c.getValue()); repaint(); };
        addChildComponent(c);
    }
    juce::String suggestName() const
    {
        const auto base = state_.currentMultiName.isEmpty() ? juce::String("New Multi") : state_.currentMultiName;
        if (!library_.exists(base)) return base;
        for (int n = 2;; ++n)
            if (const auto c = base + " " + juce::String(n); !library_.exists(c)) return c;
    }

    // Save under `name`, or (if it is empty) only read the synth into the project.
    // The plugin already holds the sounds, volume, pan and transpose of a multi it knows, and
    // those are what get saved. Only the settings it doesn't show come from the synth.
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
        saveAnyway_ = name.isNotEmpty() && engine_.isMultiLive();
        // With only the multi selected, finish on voice 1 so the name at the top has a voice to show.
        start(engine_.readMulti(saveAnyway_, engine_.getActiveVoice() < 0 ? 0 : -1));
    }
    void saveOver()
    {
        const auto n = selectedName();
        if (n.isEmpty()) return;
        confirm("Replace Multi?", "Replace \"" + n + "\" with the multi you're working on?", "Replace",
                [this, n] { captureTo(n); });
    }
    void loadSelected(int voiceAfter = 0)
    {
        if (!shown_.isValid()) return;
        const auto n = selectedName();
        onReadDone_ = [this, n] { state_.currentMultiName = n; select(n); };
        start(engine_.loadMulti(shown_, voiceAfter));
    }
    void sendProject() { engine_.flushEdits(); onReadDone_ = nullptr; start(engine_.loadMulti(engine_.getCurrentMulti())); }
    void start(const juce::String& error)
    {
        if (error.isNotEmpty()) { onReadDone_ = nullptr; saveAnyway_ = false; alert("Multi", error); }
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
    bool saveAnyway_ = false;
    int  hoverVoice_ = -1;
    bool handledOnPress_ = false;
    static constexpr int kColumns[] = { 50, 130, 60, 76, 76, 84 };
    std::array<std::array<juce::Slider, MultiSnapshot::kNumVoices>, MultiSnapshot::kNumEditable> cells_;
    std::array<VfdDropdown, MultiSnapshot::kNumVoices> pans_ { VfdDropdown { "" }, VfdDropdown { "" }, VfdDropdown { "" },
                                                               VfdDropdown { "" }, VfdDropdown { "" }, VfdDropdown { "" } };
    juce::Rectangle<int> tableArea_, projectArea_;
    HardwareButtonLookAndFeel laf_;
    juce::ListBox list_;
    juce::TextButton load_ {"LOAD"}, saveAs_ {"SAVE AS"}, save_ {"SAVE"}, rename_ {"RENAME"}, delete_ {"DELETE"},
                     read_ {"READ FROM SYNTH"}, send_ {"SEND TO SYNTH"};
};
