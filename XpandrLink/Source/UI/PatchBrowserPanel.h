/*
  PatchBrowserPanel.h
  Floating dropdown patch library browser.
  Opened by clicking the VFD patch-name area in the title bar.
  (Split into .h/.cpp — TASK-13a)
*/
#pragma once
#include <JuceHeader.h>
#include <vector>
#include "ThemeData.h"
#include "../Data/PatchLibrary.h"
#include "../Engine/MidiEngine.h"

class PatchBrowserPanel : public juce::Component,
                          public juce::ListBoxModel
{
public:
    // ---- Callbacks set by EditorTabComponent --------------------------------
    std::function<void()>                         onClose;
    std::function<void(const PatchEntry&, int)>   onPatchLoaded;
    std::function<void(const juce::String&)>      onPatchRenamed;
    // Returns freshly-encoded current editor SysEx (also sets MidiEngine cache)
    std::function<std::vector<uint8_t>()>         getCurrentSysex;
    std::function<juce::String()>                 getCurrentPatchName;

    PatchBrowserPanel(PatchLibrary& library, MidiEngine& engine);
    ~PatchBrowserPanel() override;

    // Reload from DB and repaint
    void refresh();

    // When true, selecting a patch only fires onPatchLoaded with the entry — it does
    // NOT load the patch into the editor/hardware (which would broadcast onPatchReceived
    // and clobber unrelated state, e.g. Morph's Patch A). Used by the Morph "Load B"
    // browser. Default false = normal load-into-editor behaviour.
    void setSelectOnlyMode(bool b) { selectOnly_ = b; }

    // The patches currently visible under the active filter, in display order.
    std::vector<PatchEntry> getFilteredEntries() const;

    // Current Favorites/All filter scope.
    bool isShowingFavoritesOnly() const { return showFavoritesOnly_; }

    // Sets the Favorites/All filter scope, updates the ALL/FAV button visuals
    // to match, and re-applies the filter. This is the single source of truth
    // for filter scope — TimbreSpacePanel's own ALL/FAV toggle never stores
    // this value itself, only renders what it's told.
    void setShowFavoritesOnly(bool showFavoritesOnly);

    // Show only patches that have all of these tags, or only those without any.
    void setTagFilter(const juce::StringArray& tags, bool untaggedOnly = false);
    juce::StringArray getTagFilter() const { return tagFilter_; }

    // ---- Component overrides ------------------------------------------------
    void visibilityChanged() override;
    void paint(juce::Graphics& g) override;
    void resized() override;

    // ---- ListBoxModel -------------------------------------------------------
    int getNumRows() override { return (int)filteredIndices_.size(); }
    void selectedRowsChanged(int lastRowSelected) override;
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool isSelected) override;
    void listBoxItemClicked(int row, const juce::MouseEvent& e) override;
    void listBoxItemDoubleClicked(int row, const juce::MouseEvent& e) override;
    void backgroundClicked(const juce::MouseEvent&) override;

    // The click being handled right now is not a click outside: stay open.
    void keepOpenForThisClick() { showedAt_ = juce::Time::currentTimeMillis(); }

    // ---- Desktop::MouseListener — click-outside dismissal ------------------
    void mouseDown(const juce::MouseEvent& e) override;

private:
    static constexpr int kHeaderH = 36;
    static constexpr int kFooterH = 36;
    static constexpr int kStatusH = 36;  // two rows: patch count + library folder path

    PatchLibrary& library_;
    MidiEngine&   midiEngine_;

    juce::TextButton  btnPrev_, btnNext_;
    juce::TextEditor  searchBox_;

    // The x inside the search box.
    struct ClearButton : juce::Button
    {
        ClearButton() : juce::Button("Clear search") { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
        void paintButton(juce::Graphics& g, bool over, bool) override
        {
            const auto c = getLocalBounds().toFloat().withSizeKeepingCentre(8.0f, 8.0f);
            g.setColour(over ? juce::Colours::white : juce::Colour(0xff888888));
            g.drawLine({ c.getTopLeft(), c.getBottomRight() }, 1.5f);
            g.drawLine({ c.getTopRight(), c.getBottomLeft() }, 1.5f);
        }
    };
    ClearButton       btnClearSearch_;
    juce::TextButton  btnAll_, btnFav_, btnSort_, btnTags_, btnClose_;
    juce::ListBox     listBox_;
    juce::TextButton  btnImport_, btnSave_, btnSaveAs_, btnRename_, btnRemove_, btnRemoveDupes_, btnStore_, btnTag_;
    juce::Label       statusLabel_;
    juce::TextButton  btnFolder_;
    juce::Label       folderLabel_;

    juce::Array<int>  filteredIndices_;
    bool              showFavoritesOnly_ = false;
    juce::StringArray tagFilter_;               // patches must have all of these
    bool              untaggedOnly_      = false;
    int               selectedRow_       = -1;
    juce::String      selectedId_;              // the patch itself; rows move when the list changes

    // Where each list (ALL, FAV) was left.
    struct ListPlace { juce::String patchId; int scrollY = 0; bool visited = false; };
    ListPlace         places_[2];
    int               loadGeneration_    = 0;   // cancels stale debounced loads
    bool              selectOnly_        = false; // report-only selection (Morph Load B)
    juce::int64       showedAt_          = 0;   // time panel became visible (ms)

    std::unique_ptr<juce::FileChooser> fileChooser_;
    std::unique_ptr<juce::FileChooser> folderChooser_;

    // ---- Helpers ------------------------------------------------------------
    void setupNavBtn(juce::TextButton& btn, const juce::String& text);
    void setupFilterBtn(juce::TextButton& btn, const juce::String& text);
    void setupActionBtn(juce::TextButton& btn, const juce::String& text);

    // Step to the previous (-1) or next (+1) patch in the filtered list and load it.
    void stepBy(int delta);

    void applyFilter();
    void setSelectedRow(int row);
    void updateActionButtons();
    void loadPatch(int libIdx);

    // ---- Footer button actions ----------------------------------------------
    // Single Import handles both single-patch and bank (.syx) files — the library
    // auto-detects how many patches each file contains.
    void doImport();
    void importFiles(const juce::Array<juce::File>& files);
    void doSaveCurrent();
    void doSaveAs();
    void promptSaveAs(const juce::String& suggested, const juce::StringArray& tags);
    void confirmReplace(const juce::String& name, const juce::StringArray& tags);
    void saveCopyAs(const juce::String& newName, const juce::StringArray& tags);
    void doRename();
    void doRemove();
    void doStore();
    void confirmAndStore(int slot);
    void cycleSort();
    void updateSortButtonLabel();
    void doEditTags(juce::Array<int> libIdxs);
    juce::Array<int> selectedLibraryIndices() const;
    juce::StringArray currentPatchTags() const;
    void showTagFilterMenu();
    void updateTagFilterButton();
    void updateFolderLabel();
    void doChooseFolder();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PatchBrowserPanel)
};
