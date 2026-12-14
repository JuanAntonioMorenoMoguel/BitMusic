#pragma once
#include "BitMusic/Master.h"

#include <BitMotor/Audio/Music.h>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

// Songs as WAV files: PCM, stereo, at BitMotor's 48000 Hz, 16 or 24 bits. The same song always gives the same
// bytes (the dither of a mastered export is random, but always the same random).
//     ExportWav(song, "out/theme.wav", 2);                     // Order, then once more from Loop
//     ExportWav(song, "out/single.wav", {.Master = true});      // ready for a distributor: -14 LUFS, 24 bits
//     ExportStems(song, "out/stems");                          // one WAV per channel
namespace BitMusic {

struct ExportOptions {
    // Order once, then from Loop this many times minus one.
    int Passes = 1;
    // Mastered for streaming (see Master.h); then it is 24 bits with dither unless Bits says otherwise.
    bool Master = false;
    MasterOptions Mastering{};
    // 16 or 24; 0: 24 when mastered, 16 if not.
    int Bits = 0;
};

// A whole WAV file from interleaved stereo samples (-1..1; louder ones are clipped). `bits` 16 or 24;
// `dither` adds triangular noise of one step before rounding (for a final master).
std::vector<std::uint8_t> EncodeWav(std::span<const float> stereo, int sampleRate = 48000, int bits = 16,
                                    bool dither = false);
// Song::Render(passes) written as a WAV file (relative paths: next to the working folder). false if it
// cannot be written (logged).
bool ExportWav(const BitMotor::Song& song, const std::filesystem::path& path, int passes = 1);
// The same with options; `report` gets the mastering's numbers when it is mastered.
bool ExportWav(const BitMotor::Song& song, const std::filesystem::path& path, const ExportOptions& options,
               MasterReport* report = nullptr);
// One WAV per channel in `folder` ("01 lead.wav", "02 bass.wav"...), each the channel alone with its share of
// the reverb and the delay, not mastered: they add up to the song. Returns the files written (empty if one
// could not be written).
std::vector<std::filesystem::path> ExportStems(const BitMotor::Song& song, const std::filesystem::path& folder,
                                               const ExportOptions& options = {});

} // namespace BitMusic
