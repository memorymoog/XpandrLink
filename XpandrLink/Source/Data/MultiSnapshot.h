#pragma once
#include <JuceHeader.h>
#include <array>
#include <cstdint>
#include <vector>
#include "PatchSysexFile.h"

// One complete multi: the synth's own multi settings plus all six sounds.
//
// The hardware's multi stores only patch NUMBERS, so on its own it breaks as soon as one of
// those patches changes. This carries the sounds themselves and depends on nothing stored in
// the synth.
//
// Settings layout (58 values, each sent as two 7-bit bytes), established on an Xpander in
// December 2026; the published spec doesn't document it:
//    0-5   transpose, voices 1-6      6-11  volume (0-63)      12-17  pan (0=LEFT .. 6=RIGHT,
//                                                                7=DIR, own output only)
//    26-31 control source (8 + MIDI channel)                    50-57  name, ASCII
// Everything else is carried through untouched.
struct MultiSnapshot
{
    static constexpr int kNumSettings  = 58;
    static constexpr int kNumVoices    = 6;
    static constexpr int kMessageBytes = 6 + kNumSettings * 2 + 1;   // 123

    std::array<uint8_t, kNumSettings> settings {};
    std::array<std::vector<uint8_t>, kNumVoices> voices;   // 399-byte single-patch dumps

    bool isValid() const
    {
        for (const auto& v : voices)
            if (v.size() != 399 || !PatchSysexFile::isPatch399Block(v, 0)) return false;
        return true;
    }

    // Same settings and sounds. The device id and slot number inside a dump don't matter.
    bool sameAs(const MultiSnapshot& o) const
    {
        if (settings != o.settings) return false;
        for (size_t v = 0; v < voices.size(); ++v)
            if (voices[v].size() != o.voices[v].size() || voices[v].size() < 6
                || !std::equal(voices[v].begin() + 6, voices[v].end(), o.voices[v].begin() + 6)) return false;
        return true;
    }

    // The settings that can be edited live. Each has its own page on the synth, where knob N
    // is voice N (verified on hardware).
    enum Setting { Transpose, Volume, Pan, kNumEditable };
    static int  pageOf(Setting s)     { return s == Transpose ? 0x60 : s == Volume ? 0x67 : 0x61; }
    static int  indexOf(Setting s)    { return s == Transpose ? 0 : s == Volume ? 6 : 12; }
    int  get(Setting s, int v) const  { return s == Transpose ? transpose(v) : settings[(size_t)(indexOf(s) + v)]; }
    void set(Setting s, int v, int value)
    {
        const int lo = s == Transpose ? -63 : 0, hi = s == Pan ? kPanDirect : 63;
        settings[(size_t)(indexOf(s) + v)] = (uint8_t)juce::jlimit(lo, hi, value);
    }
    // Past RIGHT: out of the mix and on the voice's own output jack (verified on hardware).
    static constexpr int kPanDirect = 7;
    static juce::String panName(int p)
    {
        const char* names[] = { "LEFT", "LF2", "LF1", "MID", "RT1", "RT2", "RIGHT", "DIR" };
        return p >= 0 && p <= kPanDirect ? juce::String(names[p]) : juce::String("?");
    }

    int transpose(int v) const { return (int)(int8_t)settings[(size_t)v]; }
    int volume(int v) const    { return settings[(size_t)(6 + v)]; }
    juce::String pan(int v) const { return panName(settings[(size_t)(12 + v)]); }
    juce::String source(int v) const
    {
        const int s = settings[(size_t)(26 + v)];
        return s >= 9 && s <= 24 ? "CH " + juce::String(s - 8) : juce::String("--");
    }
    juce::String voiceName(int v) const
    {
        return voices[(size_t)v].size() == 399
             ? PatchSysexFile::extractNameFromSysex(voices[(size_t)v]).trim() : juce::String();
    }
    void setHardwareName(const juce::String& name)
    {
        const auto n = name.toUpperCase().retainCharacters(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -+/.").paddedRight(' ', 8);
        for (int i = 0; i < 8; ++i) settings[(size_t)(50 + i)] = (uint8_t)n[i];
    }

    std::vector<uint8_t> settingsMessage(uint8_t deviceId, uint8_t slot) const
    {
        std::vector<uint8_t> m { 0xF0, 0x10, deviceId, 0x01, 0x01, slot };
        for (auto s : settings) { m.push_back(s & 0x7F); m.push_back(s >> 7); }
        m.push_back(0xF7);
        return m;
    }
    // `body` is the SysEx payload without F0/F7.
    bool readSettings(const uint8_t* body, int len)
    {
        if (len != kMessageBytes - 2 || body[2] != 0x01 || body[3] != 0x01) return false;
        for (int i = 0; i < kNumSettings; ++i)
            settings[(size_t)i] = (uint8_t)((body[5 + 2 * i] & 0x7F) | ((body[6 + 2 * i] & 1) << 7));
        return true;
    }

    std::unique_ptr<juce::XmlElement> toXml(const juce::String& name) const
    {
        auto xml = std::make_unique<juce::XmlElement>("XpanderMulti");
        xml->setAttribute("version", 1);
        xml->setAttribute("name", name);
        xml->setAttribute("settings", juce::String::toHexString(settings.data(), (int)settings.size(), 0));
        for (int v = 0; v < kNumVoices; ++v)
        {
            auto* e = xml->createNewChildElement("Voice");
            e->setAttribute("name", voiceName(v));   // for people reading the file
            e->setAttribute("sysex", juce::String::toHexString(voices[(size_t)v].data(),
                                                               (int)voices[(size_t)v].size(), 0));
        }
        return xml;
    }
    // Returns false and leaves `out` alone unless the whole multi is intact.
    static bool fromXml(const juce::XmlElement* xml, MultiSnapshot& out, juce::String& name)
    {
        if (xml == nullptr || !xml->hasTagName("XpanderMulti")) return false;
        MultiSnapshot s;
        juce::MemoryBlock mb;
        mb.loadFromHexString(xml->getStringAttribute("settings"));
        if (mb.getSize() != (size_t)kNumSettings) return false;
        std::memcpy(s.settings.data(), mb.getData(), mb.getSize());
        int v = 0;
        for (auto* e : xml->getChildWithTagNameIterator("Voice"))
        {
            if (v >= kNumVoices) return false;
            mb.reset();
            mb.loadFromHexString(e->getStringAttribute("sysex"));
            const auto* p = static_cast<const uint8_t*>(mb.getData());
            s.voices[(size_t)v++].assign(p, p + mb.getSize());
        }
        if (v != kNumVoices || !s.isValid()) return false;
        out  = std::move(s);
        name = xml->getStringAttribute("name");
        return true;
    }
};
