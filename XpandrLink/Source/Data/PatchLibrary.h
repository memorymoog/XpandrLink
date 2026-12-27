/*
  PatchLibrary.h
  SQLite-backed catalog of Xpander/Matrix-12 single-patch .syx files.
*/
#pragma once
#include <JuceHeader.h>
#include <map>
#include <vector>
#include "PatchSysexFile.h"

struct PatchEntry
{
    juce::String id;              // UUID — stable even if file is renamed
    juce::String name;            // 8-char patch name from SysEx bytes 188-195
    juce::StringArray tags;       // lower case, sorted
    juce::File   file;            // absolute path on disk
    bool         favorite     = false;
    bool         isDuplicate  = false; // true if another entry has identical content
    juce::int64  dateAdded    = 0;    // epoch seconds
    juce::String contentHash;         // FNV-1a hex; cached in DB to avoid per-refresh re-read
};

class PatchLibrary
{
public:
    PatchLibrary();
    ~PatchLibrary();

    // Opens (or creates) the database. Call before any other method.
    void open();
    void close();
    bool isOpen() const;

    // Default paths
    static juce::File defaultDbFile();      // AppSupport/XpandrLink/PatchLibrary.db
    static juce::File defaultLibraryRoot(); // ~/Documents/OberheimPatches/Library (user-definable)

    // Library root — all imports are copied here
    void       setLibraryRoot(const juce::File& dir);
    juce::File getLibraryRoot() const { return libraryRoot_; }

    // Import a single .syx file: copy to libraryRoot, add to DB.
    // Returns new cache index, or -1 if duplicate / invalid.
    int importPatch(const juce::File& sourceFile);

    // Import a bank (AllDataDump) file: extract all 399-byte single patches,
    // write each to libraryRoot/<bankStem>/<name>_NN.syx, add all to DB.
    // Returns number of patches extracted.
    int importBankFile(const juce::File& bankFile);

    // Unified import: auto-detects single vs. bank by counting 399-byte patch
    // blocks. Returns number of patches imported (0 on failure).
    int importFile(const juce::File& sourceFile);

    // Number of valid 399-byte single-patch blocks in a file (0 if none) — public so
    // the UI can tell a single patch from a bank.
    static int patchCountInFile(const juce::File& file) { return PatchSysexFile::countPatchesInFile(file); }

    // ---- Tags ----
    // "Bass, dark ,bass" -> { "bass", "dark" }
    static juce::StringArray parseTags(const juce::String& text);
    void setTags(int index, const juce::StringArray& tags);   // write-through; re-sorts on refresh()
    // Edit several patches at once: `before` are the tags they were shown as sharing.
    // Tags taken away or added there change on every patch; its other tags stay.
    void editTags(const juce::Array<int>& indices, const juce::StringArray& before, const juce::StringArray& after);
    juce::StringArray commonTags(const juce::Array<int>& indices) const;
    std::map<juce::String, int> getAllTags() const;           // tag -> number of patches

    // Patch names are 8 characters, upper case, on the hardware. All name comparisons use this.
    static juce::String normaliseName(const juce::String& name);
    // Cache index of the patch saveCurrentPatch() would overwrite for this name, or -1.
    int findByName(const juce::String& name) const;
    // A free name based on `base` ("PUBRAZZ1" -> "PUBRAZ 2"), always within 8 characters.
    juce::String suggestUniqueName(const juce::String& base) const;
    static juce::String makeUniqueName(const juce::String& base,
                                       const std::function<bool(const juce::String&)>& isTaken);

    // Write current editor SysEx as a new patch file and DB entry. An existing patch with
    // the same name is overwritten in place -- callers must confirm that with the user.
    // Returns new cache index, or -1 on failure.
    int saveCurrentPatch(const std::vector<uint8_t>& sysex399, const juce::String& name);

    // Query — indices into internal cache
    int getNumPatches() const         { return (int)cache_.size(); }
    const PatchEntry& getPatch(int i) const { return cache_[(size_t)i]; }

    // Returns cache indices matching query string and filter.
    // A patch must have all of `tags`. untaggedOnly shows patches without any instead.
    juce::Array<int> search(const juce::String& query, bool favoritesOnly,
                            const juce::StringArray& tags = {}, bool untaggedOnly = false) const;

    // Write-through mutations
    void toggleFavorite(int index);
    void renamePatch(int index, const juce::String& newName);  // updates DB + renames file
    void removePatch(int index);          // removes DB row; file stays on disk
    void removePatches(const juce::Array<int>& indices); // batch remove by cache index
    void removeDuplicates();             // removes all entries with isDuplicate==true

    // Display sort order for the in-memory cache (search() returns indices in this order).
    enum class SortMode { Name, DateAdded, Tags };
    void     setSortMode(SortMode m);
    SortMode getSortMode() const { return sortMode_; }

    // Reload cache from DB (call after external changes)
    void refresh();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    juce::File libraryRoot_;
    std::vector<PatchEntry> cache_;
    SortMode   sortMode_ = SortMode::Name;

    // Reorder cache_ in place per sortMode_. Called at the end of refresh() and by
    // setSortMode(). Duplicate marking always runs on name order first, so the
    // canonical (non-dup) entry is independent of the chosen display sort.
    void applySort();

    // Insert a new row; refresh() is NOT called — caller is responsible.
    bool insertRow(const juce::String& id, const juce::String& name,
                   const juce::File& file);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PatchLibrary)
};
