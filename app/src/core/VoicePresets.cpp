#include "core/VoicePresets.h"

namespace sm {

juce::String VoicePreset::name() const
{
    return table != nullptr ? juce::String::fromUTF8(table->nameKo) : K("원래 목소리");
}

const std::vector<VoicePreset>& voicePresets()
{
    // order and groups of the list; every value comes from singdsp_presets::kPresets
    static const std::vector<VoicePreset> list = [] {
        std::vector<VoicePreset> l;
        l.push_back({ "original", 0, nullptr });
        const struct { const char* id; int group; } order[] = {
            { "female", 1 }, { "male", 1 }, { "child", 1 },
            { "giant", 2 }, { "helium", 2 }, { "robot", 2 }, { "monster", 2 }, { "alien", 2 },
            { "phone", 3 }, { "radio", 3 }, { "megaphone", 3 }, { "cave", 3 },
        };
        for (const auto& o : order)
            if (const auto* p = singdsp_presets::find(o.id)) l.push_back({ p->id, o.group, p });
        // a preset the core adds later still shows up (at the end of the devices)
        for (const auto& p : singdsp_presets::kPresets) {
            bool listed = false;
            for (const auto& x : l) listed = listed || (x.table == &p);
            if (!listed) l.push_back({ p.id, 3, &p });
        }
        return l;
    }();
    return list;
}

int voicePresetIndex(const juce::String& id)
{
    const auto& t = voicePresets();
    for (size_t i = 0; i < t.size(); ++i)
        if (id == t[i].id) return (int) i;
    return 0;
}

const singdsp_presets::Variant& voiceVariant(const VoicePreset& p, bool highVoice)
{
    static const singdsp_presets::Variant none;
    if (p.table == nullptr) return none;
    return highVoice ? p.table->female : p.table->male;
}

VoiceChange resolveVoiceChange(const AppSettings& s)
{
    VoiceChange vc;
    vc.preset = voicePresetIndex(s.voicePreset);
    if (vc.preset == 0) return vc;   // original: nothing at all
    const auto& p = voicePresets()[(size_t) vc.preset];
    const auto& v = voiceVariant(p, s.voiceHigh);
    const auto adj = s.voiceAdjustFor(p.id);
    vc.on = true;
    vc.snap = v.snap;
    vc.semitones = juce::jlimit(-12, 12, v.transpose + adj.pitch);
    vc.formant = v.formant;
    vc.throat = juce::jlimit(0.5f, 2.0f, v.throat * adj.throatScale);   // 굵기: relative to the preset
    vc.lockNote = v.lockNote;
    vc.color = v.color;
    return vc;
}

singdsp::TuneParams talkTuneFor(const singdsp::TuneParams& base, const VoiceChange& vc)
{
    auto t = base;
    t.bypass = false;
    singdsp_presets::Variant v;   // the table's own rule for applying a variant
    v.snap = vc.snap;
    v.transpose = vc.semitones;
    v.formant = vc.formant;
    v.throat = vc.throat;
    v.lockNote = vc.lockNote;
    singdsp::ColorParams unused;
    singdsp_presets::apply(v, t, unused);
    return t;
}

singdsp::TuneParams singTuneFor(const singdsp::TuneParams& base, const VoiceChange& vc)
{
    if (!vc.on) return base;
    auto t = base;
    t.transpose = juce::jlimit(-12, 12, base.transpose + vc.semitones);
    t.formant = vc.formant;
    t.throat = vc.throat;
    return t;
}

}  // namespace sm
