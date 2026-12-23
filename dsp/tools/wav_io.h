// Minimal WAV reader/writer (no external libraries).
// Reads PCM 16/24/32-bit int and 32/64-bit float, any channel count (mixed to mono).
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace singdsp_wav {

enum class SampleFormat { Int16, Int24, Float32 };

struct MonoAudio {
    double sampleRate = 48000.0;
    std::vector<float> samples;
    int sourceChannels = 1;
    int sourceBits = 16;
    bool sourceFloat = false;
    std::vector<float> interleaved;  // all source channels (frames * sourceChannels), only with keepChannels
};

// Returns false and fills error on failure. keepChannels also fills out.interleaved.
bool readMono(const std::filesystem::path& path, MonoAudio& out, std::string& error, bool keepChannels = false);
bool writeMono(const std::filesystem::path& path, const std::vector<float>& samples, double sampleRate,
               SampleFormat format, std::string& error);
// interleaved: frames * channels samples
bool writeInterleaved(const std::filesystem::path& path, const std::vector<float>& interleaved, int channels,
                      double sampleRate, SampleFormat format, std::string& error);

}  // namespace singdsp_wav
