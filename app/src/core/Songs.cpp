#include "core/Songs.h"

namespace sm {

bool Song::operator==(const Song& o) const
{
    return id == o.id && title == o.title && mrFile == o.mrFile && harmonyFile == o.harmonyFile && key == o.key
        && scale == o.scale && keyShift == o.keyShift;
}

juce::var SongLibrary::toVar() const
{
    auto* root = new juce::DynamicObject();
    root->setProperty("version", 1);
    juce::Array<juce::var> list;
    for (const auto& s : songs) {
        auto* o = new juce::DynamicObject();
        o->setProperty("id", s.id);
        o->setProperty("title", s.title);
        o->setProperty("mr", s.mrFile);
        o->setProperty("harmony", s.harmonyFile);
        o->setProperty("key", s.key);
        o->setProperty("scale", (int) s.scale);
        o->setProperty("keyShift", s.keyShift);
        list.add(juce::var(o));
    }
    root->setProperty("songs", list);
    return juce::var(root);
}

SongLibrary SongLibrary::fromVar(const juce::var& v)
{
    SongLibrary lib;
    const auto* list = v.getProperty("songs", {}).getArray();
    if (list == nullptr) return lib;
    for (const auto& o : *list) {
        if (!o.isObject()) continue;
        Song s;
        s.id = o.getProperty("id", "").toString();
        s.title = o.getProperty("title", "").toString();
        s.mrFile = o.getProperty("mr", "").toString();
        s.harmonyFile = o.getProperty("harmony", "").toString();
        s.key = juce::jlimit(0, 11, (int) o.getProperty("key", 0));
        s.scale = (singdsp::Scale) juce::jlimit(0, 2, (int) o.getProperty("scale", 1));
        s.keyShift = Song::clampKeyShift((int) o.getProperty("keyShift", 0));   // older files: 0
        if (s.id.isEmpty()) s.id = juce::Uuid().toString();
        if (s.title.isEmpty()) s.title = juce::File(s.mrFile).getFileNameWithoutExtension();
        lib.songs.push_back(s);
    }
    return lib;
}

bool SongLibrary::load(const juce::File& f, bool* broken)
{
    if (broken) *broken = false;
    songs.clear();
    if (!f.existsAsFile()) return true;
    juce::var v;
    if (juce::JSON::parse(f.loadFileAsString(), v).failed() || !v.isObject()) {
        if (broken) *broken = true;
        return false;
    }
    *this = fromVar(v);
    return true;
}

bool SongLibrary::save(const juce::File& f) const
{
    if (!f.getParentDirectory().createDirectory()) return false;
    auto tmp = f.getSiblingFile(f.getFileName() + ".tmp");
    if (!tmp.replaceWithText(juce::JSON::toString(toVar(), false), false, false, "\n")) return false;
    return tmp.moveFileTo(f);
}

juce::File SongLibrary::defaultFile()
{
    return AppSettings::defaultFile().getSiblingFile("songs.json");
}

const Song* SongLibrary::find(const juce::String& id) const
{
    for (const auto& s : songs)
        if (s.id == id) return &s;
    return nullptr;
}

Song* SongLibrary::find(const juce::String& id)
{
    for (auto& s : songs)
        if (s.id == id) return &s;
    return nullptr;
}

Song& SongLibrary::add(const juce::File& mrFile)
{
    Song s;
    s.id = juce::Uuid().toString();
    s.mrFile = mrFile.getFullPathName();
    s.title = mrFile.getFileNameWithoutExtension();
    songs.push_back(s);
    return songs.back();
}

bool SongLibrary::remove(const juce::String& id)
{
    for (auto it = songs.begin(); it != songs.end(); ++it)
        if (it->id == id) { songs.erase(it); return true; }
    return false;
}

}  // namespace sm
