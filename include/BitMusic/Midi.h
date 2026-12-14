#pragma once
#include <BitMotor/Audio/Music.h>

#include <cstdint>
#include <filesystem>
#include <vector>

// Songs as standard MIDI files (format 1, 480 ticks per beat), to take them to another program: a tempo track
// and one track per channel, named after its instrument. One pass through Order; chords are several notes, a
// note's volume is its velocity, and "noise" channels go to the drum channel (10). Swing, humanize and row
// effects are not written.
//     ExportMidi(song, "out/theme.mid");
namespace BitMusic {

std::vector<std::uint8_t> EncodeMidi(const BitMotor::Song& song);
// false if it cannot be written (logged).
bool ExportMidi(const BitMotor::Song& song, const std::filesystem::path& path);

} // namespace BitMusic
