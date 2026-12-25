#pragma once
#include <JuceHeader.h>
#include "MultiSnapshot.h"

// Multis on disk: one self-contained file each, in Documents/OberheimPatches/Multis.
class MultiLibrary
{
public:
    explicit MultiLibrary(juce::File folder = defaultFolder()) : folder_(std::move(folder)) {}

    static juce::File defaultFolder()
    {
        return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                   .getChildFile("OberheimPatches/Multis");
    }

    juce::StringArray names() const
    {
        juce::StringArray n;
        for (const auto& f : folder_.findChildFiles(juce::File::findFiles, false, "*.xpmulti"))
            n.add(f.getFileNameWithoutExtension());
        n.sortNatural();
        return n;
    }

    static juce::String cleanName(const juce::String& name)
    {
        return juce::File::createLegalFileName(name.trim()).trim();
    }
    juce::File fileFor(const juce::String& name) const
    {
        return folder_.getChildFile(cleanName(name) + ".xpmulti");
    }
    bool exists(const juce::String& name) const { return fileFor(name).existsAsFile(); }

    bool save(const juce::String& name, const MultiSnapshot& s) const
    {
        if (cleanName(name).isEmpty() || !s.isValid() || !folder_.createDirectory()) return false;
        return s.toXml(cleanName(name))->writeTo(fileFor(name));   // via a temp file, so never half-written
    }
    bool load(const juce::String& name, MultiSnapshot& out) const
    {
        juce::String storedName;
        return MultiSnapshot::fromXml(juce::parseXML(fileFor(name)).get(), out, storedName);
    }
    bool rename(const juce::String& from, const juce::String& to) const
    {
        MultiSnapshot s;
        if (exists(to) || !load(from, s)) return false;
        s.setHardwareName(cleanName(to));
        return save(to, s) && fileFor(from).deleteFile();
    }
    bool remove(const juce::String& name) const { return fileFor(name).moveToTrash(); }

private:
    juce::File folder_;
};
