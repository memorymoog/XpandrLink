/*
  PatchBrowserPlaceTest.h
  ALL and FAV each remember their patch and scroll position, and changing what the list shows
  never moves the highlight to a different patch or loads one.
*/
#pragma once
#include <JuceHeader.h>
#include "MultiTransferTest.h"
#include "EditorStateTest.h"
#include "../UI/PatchBrowserPanel.h"
#include "../../ThirdParty/sqlite/sqlite3.h"

class PatchBrowserPlaceTest : public juce::UnitTest
{
public:
    PatchBrowserPlaceTest() : juce::UnitTest("Patch browser place", "Editor") {}

    void runTest() override
    {
        beginTest("ALL and FAV remember where they were");

        auto dir = juce::File::createTempFile("browser");
        dir.createDirectory();
        PatchLibrary lib;
        lib.open();
        const auto userRoot = lib.getLibraryRoot();
        lib.setLibraryRoot(dir.getChildFile("lib"));
        for (int i = 0; i < 60; ++i)
        {
            const auto name = "QZ" + juce::String(i).paddedLeft('0', 2);
            const auto p = MultiTransferTest::makePatch(name, (uint8_t)(1 + i));
            const auto f = dir.getChildFile(name + ".syx");
            f.replaceWithData(p.data(), p.size());
            lib.importPatch(f);
        }
        auto indexOf = [&](const juce::String& name) {
            for (int i = 0; i < lib.getNumPatches(); ++i) if (lib.getPatch(i).name.trim() == name) return i;
            return -1;
        };
        for (int i = 0; i < 60; i += 2) lib.toggleFavorite(indexOf("QZ" + juce::String(i).paddedLeft('0', 2)));

        {
            MultiTransferTest::Rig r;
            PatchBrowserPanel panel(lib, *r.engine);
            panel.setSize(540, 540);
            auto* list = EditorStateTest::findChild<juce::ListBox>(panel);
            expect(list != nullptr);
            int loads = 0;
            panel.onPatchLoaded = [&](const PatchEntry&, int) { ++loads; };

            auto rowOf = [&](const juce::String& name) {
                const auto e = panel.getFilteredEntries();
                for (size_t i = 0; i < e.size(); ++i) if (e[i].name.trim() == name) return (int)i;
                return -1;
            };
            auto selected = [&] {
                const auto e = panel.getFilteredEntries();
                const int row = list->getSelectedRow();
                return row >= 0 && row < (int)e.size() ? e[(size_t)row].name.trim() : juce::String();
            };
            auto choose = [&](const juce::String& name) {      // as with the arrow keys
                list->selectRow(rowOf(name));
                EditorStateTest::pump(250);
            };
            auto scrollY = [&] { return list->getViewport()->getViewPositionY(); };

            choose("QZ41");
            const int allY = scrollY();
            expect(allY > 0);
            expectEquals(loads, 1);

            panel.setShowFavoritesOnly(true);
            expectEquals(selected(), juce::String(), "QZ41 is no favorite: nothing may be highlighted");
            choose("QZ58");
            list->getViewport()->setViewPosition(0, 200);      // scrolled away from the selection
            expectEquals(loads, 2);

            panel.setShowFavoritesOnly(false);
            expectEquals(selected(), juce::String("QZ41"));
            expectEquals(scrollY(), allY);

            panel.setShowFavoritesOnly(true);
            expectEquals(selected(), juce::String("QZ58"));
            expectEquals(scrollY(), 200);
            panel.refresh();                                   // closing and opening the browser
            expectEquals(scrollY(), 200);

            EditorStateTest::pump(400);
            expectEquals(loads, 2, "switching lists must not load anything");

            // Searching: the highlight stays with the patch, or goes away and comes back.
            auto* search = EditorStateTest::findChild<juce::TextEditor>(panel);
            search->setText("QZ5", true); EditorStateTest::pump(50);
            expectEquals(selected(), juce::String("QZ58"));
            search->setText("QZ1", true); EditorStateTest::pump(50);
            expectEquals(selected(), juce::String());
            search->setText("", true);    EditorStateTest::pump(300);
            expectEquals(selected(), juce::String("QZ58"));
            expectEquals(loads, 2);

            beginTest("tags: parse, edit several patches, filter, search, persist");
            expect(PatchLibrary::parseTags(" Bass, dark ;bass,, ") == juce::StringArray({ "bass", "dark" }));
            lib.setTags(indexOf("QZ02"), { "Bass", "dark" });
            lib.setTags(indexOf("QZ03"), { "bass", "qzpluck" });
            juce::Array<int> both { indexOf("QZ02"), indexOf("QZ03") };
            expect(lib.commonTags(both) == juce::StringArray({ "bass" }));
            lib.editTags(both, { "bass" }, { "qzlow" });       // swap the shared tag, keep the others
            expect(lib.getPatch(indexOf("QZ02")).tags == juce::StringArray({ "dark", "qzlow" }));
            expect(lib.getPatch(indexOf("QZ03")).tags == juce::StringArray({ "qzlow", "qzpluck" }));

            panel.setShowFavoritesOnly(false);
            panel.setTagFilter({ "qzlow" });
            expectEquals(panel.getNumRows(), 2);
            panel.setTagFilter({ "qzlow", "qzpluck" });
            expectEquals(panel.getNumRows(), 1, "several tags narrow it down");
            panel.setTagFilter({ "qzlow" });
            panel.setShowFavoritesOnly(true);
            expectEquals(panel.getNumRows(), 1, "combines with FAV: QZ02 only");
            panel.setShowFavoritesOnly(false);
            panel.setTagFilter({}, true);
            expectEquals(rowOf("QZ02"), -1);
            expect(rowOf("QZ04") >= 0);
            panel.setTagFilter({});
            search->setText("qzplu", true); EditorStateTest::pump(50);
            expectEquals(panel.getNumRows(), 1, "the search box finds tags too");
            juce::Button* clear = nullptr;
            for (auto* c : panel.getChildren())
                if (auto* b = dynamic_cast<juce::Button*>(c)) if (b->getName() == "Clear search") clear = b;
            expect(clear != nullptr && clear->isVisible());
            clear->onClick(); EditorStateTest::pump(50);
            expect(search->isEmpty() && !clear->isVisible());
            expect(panel.getNumRows() >= 60);

            // Saving over a patch, renaming it and reopening the library all keep its tags.
            const auto bytes = MultiTransferTest::makePatch("QZ03", 99);
            expect(lib.saveCurrentPatch(bytes, "QZ03") >= 0);
            lib.renamePatch(indexOf("QZ03"), "QZ3X");
            PatchLibrary again; again.open();
            bool found = false;
            for (int i = 0; i < again.getNumPatches(); ++i)
                if (again.getPatch(i).name.trim() == "QZ3X")
                    found = again.getPatch(i).tags == juce::StringArray({ "qzlow", "qzpluck" });
            expect(found);

            // A library from before tags: its descriptions go, everything else stays.
            sqlite3* db = nullptr;
            auto sql = [&](const char* s) { return sqlite3_exec(db, s, nullptr, nullptr, nullptr) == SQLITE_OK; };
            expect(sqlite3_open(PatchLibrary::defaultDbFile().getFullPathName().toRawUTF8(), &db) == SQLITE_OK);
            expect(sql("ALTER TABLE patches ADD COLUMN description TEXT NOT NULL DEFAULT 'old';"));
            sqlite3_close(db);
            PatchLibrary upgraded; upgraded.open();
            expectEquals(upgraded.getNumPatches(), lib.getNumPatches());
            sqlite3_open(PatchLibrary::defaultDbFile().getFullPathName().toRawUTF8(), &db);
            expect(!sql("SELECT description FROM patches;"), "column removed");
            expect(sql("SELECT tags, favorite FROM patches;"));
            sqlite3_close(db);

            // A tag nobody has any more must not leave the list stuck empty.
            panel.setTagFilter({ "qzpluck" });
            juce::Array<int> one { indexOf("QZ3X") };
            lib.editTags(one, { "qzpluck" }, {});
            panel.refresh();
            expect(panel.getTagFilter().isEmpty());
            expect(panel.getNumRows() >= 60);
        }

        juce::Array<int> added;
        for (int i = 0; i < lib.getNumPatches(); ++i)
            if (lib.getPatch(i).name.startsWith("QZ")) added.add(i);
        lib.removePatches(added);
        lib.setLibraryRoot(userRoot);      // the setting is stored
        dir.deleteRecursively();
    }
};

static PatchBrowserPlaceTest patchBrowserPlaceTest;
