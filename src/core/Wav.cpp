#include "BitMusic/Wav.h"

#include "BitMusic/Edit.h"

#include <BitMotor/Core/Files.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <string_view>

namespace BitMusic {

namespace {

void Put(std::vector<std::uint8_t>& bytes, std::uint32_t value, int size) {
    for (int i = 0; i < size; ++i) bytes.push_back(std::uint8_t((value >> (8 * i)) & 0xFF));
}

void Put(std::vector<std::uint8_t>& bytes, std::string_view tag) { bytes.insert(bytes.end(), tag.begin(), tag.end()); }

// Deterministic noise for the dither, -1..1 (xorshift32).
struct Noise {
    std::uint32_t State = 0x2545F491u;
    double operator()() {
        State ^= State << 13;
        State ^= State >> 17;
        State ^= State << 5;
        return double(State) / 2147483647.5 - 1.0;
    }
};

// A name that every system accepts as a file name.
std::string FileName(std::string_view text) {
    std::string name;
    for (char c : text) name += std::string_view("<>:\"/\\|?*").find(c) == std::string_view::npos && c >= ' ' ? c : '_';
    return name.empty() ? std::string("channel") : name;
}

int Bits(const ExportOptions& options) { return options.Bits == 16 || options.Bits == 24 ? options.Bits : options.Master ? 24 : 16; }

} // namespace

std::vector<std::uint8_t> EncodeWav(std::span<const float> stereo, int sampleRate, int bits, bool dither) {
    const std::uint32_t channels = 2, size = bits == 24 ? 3 : 2;
    const std::uint32_t frames = std::uint32_t(stereo.size() / channels);
    const std::uint32_t data = frames * channels * size;
    std::vector<std::uint8_t> bytes;
    bytes.reserve(44 + data);
    Put(bytes, "RIFF");
    Put(bytes, 36 + data, 4);
    Put(bytes, "WAVE");
    Put(bytes, "fmt ");
    Put(bytes, 16, 4);
    Put(bytes, 1, 2); // PCM
    Put(bytes, channels, 2);
    Put(bytes, std::uint32_t(sampleRate), 4);
    Put(bytes, std::uint32_t(sampleRate) * channels * size, 4);
    Put(bytes, channels * size, 2);
    Put(bytes, size * 8, 2);
    Put(bytes, "data");
    Put(bytes, data, 4);
    Noise noise;
    const double top = size == 3 ? 8388607.0 : 32767.0;
    for (std::size_t i = 0; i < std::size_t(frames) * channels; ++i) {
        const float sample = std::isfinite(stereo[i]) ? std::clamp(stereo[i], -1.0f, 1.0f) : 0.0f;
        if (size == 2 && !dither) { // exactly as always: the same bytes as before
            Put(bytes, std::uint16_t(std::int16_t(std::lround(sample * 32767.0f))), 2);
            continue;
        }
        double value = sample * top;
        if (dither) value += (noise() + noise()) * 0.5;
        const auto rounded = std::int32_t(std::clamp(std::round(value), -top, top));
        Put(bytes, std::uint32_t(rounded), int(size));
    }
    return bytes;
}

bool ExportWav(const BitMotor::Song& song, const std::filesystem::path& path, int passes) {
    return ExportWav(song, path, ExportOptions{.Passes = passes});
}

bool ExportWav(const BitMotor::Song& song, const std::filesystem::path& path, const ExportOptions& options,
               MasterReport* report) {
    std::vector<float> samples = song.Render(std::max(1, options.Passes));
    if (options.Master) samples = Master(samples, options.Mastering, report);
    return BitMotor::Files::WriteBytes(std::filesystem::absolute(path),
                                       EncodeWav(samples, 48000, Bits(options), options.Master));
}

std::vector<std::filesystem::path> ExportStems(const BitMotor::Song& song, const std::filesystem::path& folder,
                                               const ExportOptions& options) {
    std::vector<std::filesystem::path> files;
    const int channels = std::min(Channels(song), 64);
    for (int c = 0; c < channels; ++c) {
        const std::uint64_t muted = ~(std::uint64_t(1) << c);
        const std::vector<float> samples = song.Render(std::max(1, options.Passes), muted);
        const std::string instrument = ChannelInstrument(song, c);
        const std::filesystem::path file =
            std::filesystem::absolute(folder) / FileName(std::format("{:02} {}.wav", c + 1, instrument));
        if (!BitMotor::Files::WriteBytes(file, EncodeWav(samples, 48000, Bits(options), false))) return {};
        files.push_back(file);
    }
    return files;
}

} // namespace BitMusic
