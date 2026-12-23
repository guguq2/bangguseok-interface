#include "wav_io.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace singdsp_wav {
namespace {

uint16_t rd16(const unsigned char* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
void wr16(std::vector<unsigned char>& v, uint32_t x) {
    v.push_back(static_cast<unsigned char>(x & 0xff));
    v.push_back(static_cast<unsigned char>((x >> 8) & 0xff));
}
void wr32(std::vector<unsigned char>& v, uint32_t x) {
    wr16(v, x & 0xffff);
    wr16(v, x >> 16);
}

}  // namespace

bool readMono(const std::filesystem::path& path, MonoAudio& out, std::string& error, bool keepChannels) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        error = "cannot open input file";
        return false;
    }
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.size() < 12 || std::memcmp(data.data(), "RIFF", 4) != 0 || std::memcmp(data.data() + 8, "WAVE", 4) != 0) {
        error = "not a RIFF/WAVE file";
        return false;
    }
    size_t pos = 12;
    bool haveFmt = false;
    int format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    const unsigned char* pcm = nullptr;
    size_t pcmBytes = 0;
    while (pos + 8 <= data.size()) {
        const unsigned char* ck = data.data() + pos;
        uint32_t size = rd32(ck + 4);
        size_t body = pos + 8;
        size_t avail = data.size() - body;
        if (std::memcmp(ck, "fmt ", 4) == 0 && size >= 16 && avail >= 16) {
            format = rd16(ck + 8);
            channels = rd16(ck + 10);
            rate = rd32(ck + 12);
            bits = rd16(ck + 22);
            if (format == 0xFFFE && size >= 40 && avail >= 40) format = rd16(ck + 8 + 24);  // sub-format GUID
            haveFmt = true;
        } else if (std::memcmp(ck, "data", 4) == 0) {
            pcm = ck + 8;
            pcmBytes = size > avail ? avail : size;  // tolerate truncated / streaming headers
        }
        pos = body + size + (size & 1u);
    }
    if (!haveFmt || pcm == nullptr) {
        error = "missing fmt or data chunk";
        return false;
    }
    const bool isFloat = format == 3;
    if (!((format == 1 && (bits == 16 || bits == 24 || bits == 32)) || (isFloat && (bits == 32 || bits == 64)))) {
        error = "unsupported sample format (need PCM 16/24/32 or float 32/64)";
        return false;
    }
    if (channels < 1 || rate == 0) {
        error = "bad channel count or sample rate";
        return false;
    }
    const size_t bytesPer = static_cast<size_t>(bits / 8);
    const size_t frameBytes = bytesPer * static_cast<size_t>(channels);
    const size_t frames = pcmBytes / frameBytes;
    out.sampleRate = rate;
    out.sourceChannels = channels;
    out.sourceBits = bits;
    out.sourceFloat = isFloat;
    out.samples.assign(frames, 0.0f);
    if (keepChannels) out.interleaved.assign(frames * static_cast<size_t>(channels), 0.0f);
    else out.interleaved.clear();
    for (size_t i = 0; i < frames; ++i) {
        double sum = 0.0;
        for (int c = 0; c < channels; ++c) {
            const unsigned char* p = pcm + i * frameBytes + static_cast<size_t>(c) * bytesPer;
            double v = 0.0;
            if (isFloat && bits == 32) {
                float fv;
                std::memcpy(&fv, p, 4);
                v = fv;
            } else if (isFloat) {
                double dv;
                std::memcpy(&dv, p, 8);
                v = dv;
            } else if (bits == 16) {
                v = static_cast<int16_t>(rd16(p)) / 32768.0;
            } else if (bits == 24) {
                int32_t s = static_cast<int32_t>(p[0] | (p[1] << 8) | (p[2] << 16));
                if (s & 0x800000) s -= 0x1000000;
                v = s / 8388608.0;
            } else {
                v = static_cast<int32_t>(rd32(p)) / 2147483648.0;
            }
            if (!std::isfinite(v)) v = 0.0;
            if (keepChannels) out.interleaved[i * static_cast<size_t>(channels) + static_cast<size_t>(c)] = static_cast<float>(v);
            sum += v;
        }
        out.samples[i] = static_cast<float>(sum / channels);
    }
    return true;
}

bool writeMono(const std::filesystem::path& path, const std::vector<float>& samples, double sampleRate,
               SampleFormat format, std::string& error) {
    return writeInterleaved(path, samples, 1, sampleRate, format, error);
}

bool writeInterleaved(const std::filesystem::path& path, const std::vector<float>& samples, int channels,
                      double sampleRate, SampleFormat format, std::string& error) {
    const int bits = format == SampleFormat::Int16 ? 16 : format == SampleFormat::Int24 ? 24 : 32;
    const uint32_t ch = static_cast<uint32_t>(channels < 1 ? 1 : channels);
    const uint32_t bytesPer = static_cast<uint32_t>(bits / 8);
    const uint32_t dataBytes = static_cast<uint32_t>(samples.size()) * bytesPer;
    const uint32_t rate = static_cast<uint32_t>(std::lround(sampleRate));
    std::vector<unsigned char> v;
    v.reserve(44 + dataBytes);
    v.insert(v.end(), {'R', 'I', 'F', 'F'});
    wr32(v, 36 + dataBytes);
    v.insert(v.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    wr32(v, 16);
    wr16(v, format == SampleFormat::Float32 ? 3 : 1);
    wr16(v, ch);
    wr32(v, rate);
    wr32(v, rate * bytesPer * ch);
    wr16(v, bytesPer * ch);
    wr16(v, static_cast<uint32_t>(bits));
    v.insert(v.end(), {'d', 'a', 't', 'a'});
    wr32(v, dataBytes);
    for (float s : samples) {
        double x = std::isfinite(s) ? s : 0.0;
        if (format == SampleFormat::Float32) {
            float fx = static_cast<float>(x);
            uint32_t u;
            std::memcpy(&u, &fx, 4);
            wr32(v, u);
            continue;
        }
        if (x > 1.0) x = 1.0;
        if (x < -1.0) x = -1.0;
        if (format == SampleFormat::Int16) {
            long q = std::lround(x * 32767.0);
            wr16(v, static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(q))));
        } else {
            long q = std::lround(x * 8388607.0);
            uint32_t u = static_cast<uint32_t>(q) & 0xffffffu;
            v.push_back(static_cast<unsigned char>(u & 0xff));
            v.push_back(static_cast<unsigned char>((u >> 8) & 0xff));
            v.push_back(static_cast<unsigned char>((u >> 16) & 0xff));
        }
    }
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        error = "cannot open output file";
        return false;
    }
    f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size()));
    if (!f) {
        error = "write failed";
        return false;
    }
    return true;
}

}  // namespace singdsp_wav
