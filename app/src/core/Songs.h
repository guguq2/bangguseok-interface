// Songs.h - the song list (곡 묶음): MR file + optional harmony track + key/scale per song,
// stored as JSON in %APPDATA%\SingMode\songs.json. Message thread only.
#pragma once

#include "core/Settings.h"

#include <vector>

namespace sm {

struct Song {
    juce::String id;            // stable id (uuid), referenced by AppSettings::currentSongId
    juce::String title;
    juce::String mrFile;        // full path
    juce::String harmonyFile;   // full path, empty = MR only
    int key = 0;                // 0 = C ... 11 = B
    singdsp::Scale scale = singdsp::Scale::Major;
    int keyShift = 0;           // 키 조절: the MR and harmony track move by this many semitones (-6 ... +6);
                                // key/scale stay the original key, effectiveKey() is what is heard

    static constexpr int kMinKeyShift = -6, kMaxKeyShift = 6;
    static int clampKeyShift(int v) { return juce::jlimit(kMinKeyShift, kMaxKeyShift, v); }
    // (key + shift) wrapped into 0 ... 11, also for negative shifts
    static int effectiveKey(int key, int shift) { return (((key + shift) % 12) + 12) % 12; }
    int effectiveKey() const { return effectiveKey(key, keyShift); }

    bool hasHarmony() const { return harmonyFile.isNotEmpty(); }
    bool mrMissing() const { return mrFile.isEmpty() || !juce::File(mrFile).existsAsFile(); }
    bool harmonyMissing() const { return hasHarmony() && !juce::File(harmonyFile).existsAsFile(); }
    bool operator==(const Song& o) const;
};

class SongLibrary {
public:
    std::vector<Song> songs;

    // ok=false when the file exists but cannot be read (the list is then empty)
    bool load(const juce::File& f, bool* broken = nullptr);
    bool save(const juce::File& f) const;
    static juce::File defaultFile();  // %APPDATA%\SingMode\songs.json

    const Song* find(const juce::String& id) const;
    Song* find(const juce::String& id);
    Song& add(const juce::File& mrFile);   // title from the file name, key C major
    bool remove(const juce::String& id);

    juce::var toVar() const;
    static SongLibrary fromVar(const juce::var& v);
};

}  // namespace sm
