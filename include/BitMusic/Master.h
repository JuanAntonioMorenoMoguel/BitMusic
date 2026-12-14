#pragma once
#include <span>
#include <vector>

// Mastering a rendered song for streaming services: a gentle glue compressor, the loudness that Spotify,
// Apple Music and YouTube expect (-14 LUFS integrated, ITU-R BS.1770) and a limiter that keeps the true peak
// under the ceiling (-1 dBTP). It works on BitMotor's interleaved stereo at 48000 Hz and is deterministic.
//     MasterReport report;
//     std::vector<float> ready = Master(song.Render(), {}, &report);   // report.Loudness ~ -14
namespace BitMusic {

struct MasterOptions {
    // Integrated loudness to reach, in LUFS.
    float Loudness = -14;
    // Highest true peak, in dBTP.
    float Ceiling = -1;
    // How much the glue compressor works: 0 off .. 1 (a ratio of 1:1 .. 4:1, over -20 dB after levelling).
    float Compress = 0.5f;
};

struct MasterReport {
    // Before and after, in LUFS and dBTP; Gain is what was added to reach the loudness, in dB.
    double LoudnessBefore = 0, Loudness = 0, TruePeak = 0, Gain = 0;
};

// Integrated loudness of interleaved stereo at 48000 Hz, in LUFS (-70 or lower for silence).
double Loudness(std::span<const float> stereo);
// The highest true peak (4x oversampled), in dBTP (-200 for silence).
double TruePeak(std::span<const float> stereo);
// The mastered samples.
std::vector<float> Master(std::span<const float> stereo, const MasterOptions& options = {},
                          MasterReport* report = nullptr);

} // namespace BitMusic
