#include "BitMusic/Cli.h"

#include "AppInfo.h"
#include "BitMusic/Edit.h"
#include "BitMusic/Midi.h"
#include "BitMusic/Wav.h"

#include <BitMotor/Audio/Music.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <string_view>

namespace BitMusic {

namespace {

constexpr std::string_view Usage = R"(BitMusic )" BM_APP_VERSION R"( - music for games, for BitMotor's synthesizer.

Usage:
  bitmusic                                 open the editor
  bitmusic <song.bitmusic>                 open the editor with a song
  bitmusic export <song> [--wav <out.wav>] [--stems <folder>] [--midi <out.mid>] [options]
                                           --wav: the song as a WAV file (48000 Hz, stereo, 16-bit)
                                           --stems: one WAV per channel, in that folder
                                           --midi: a standard MIDI file (one pass through Order)
    --passes N                             Order, then N-1 times more from Loop (default 1)
    --master                               mastered for streaming: -14 LUFS, true peak -1 dBTP, 24-bit
    --lufs L, --ceiling C, --compress K    the master's loudness, peak ceiling (dBTP) and glue (0..1)
    --bits 16|24                           the WAV files' bits (default 16, or 24 with --master)
  bitmusic info <song>                     tempo, length, instruments, patterns and order
  bitmusic help                            this text
  bitmusic version                         the version
)";

// The value after `name` ("--wav out.wav" or "--wav=out.wav"), if it is there.
std::optional<std::string> Option(std::span<const std::string> args, std::string_view name) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == name && i + 1 < args.size()) return args[i + 1];
        if (args[i].starts_with(name) && args[i].size() > name.size() && args[i][name.size()] == '=')
            return args[i].substr(name.size() + 1);
    }
    return std::nullopt;
}

std::optional<BitMotor::Song> LoadSong(const std::string& path, std::ostream& error) {
    auto song = BitMotor::Song::Load(std::filesystem::absolute(path));
    if (!song) error << "bitmusic: cannot read the song " << path << '\n';
    return song;
}

bool Has(std::span<const std::string> args, std::string_view name) {
    return std::find(args.begin(), args.end(), name) != args.end();
}

template <class T> bool Number(std::span<const std::string> args, std::string_view name, T& value, std::ostream& error) {
    const auto text = Option(args, name);
    if (!text) return true;
    const auto [end, failed] = std::from_chars(text->data(), text->data() + text->size(), value);
    if (failed == std::errc() && end == text->data() + text->size()) return true;
    error << "bitmusic export: " << name << " needs a number\n";
    return false;
}

int Export(std::span<const std::string> args, std::ostream& out, std::ostream& error) {
    if (args.size() < 2 || args[1].starts_with("--")) {
        error << "bitmusic export: which song? (bitmusic export song.bitmusic --wav out.wav)\n";
        return 2;
    }
    const auto wav = Option(args, "--wav");
    const auto stems = Option(args, "--stems");
    const auto midi = Option(args, "--midi");
    if ((!wav || wav->empty()) && (!stems || stems->empty()) && (!midi || midi->empty())) {
        error << "bitmusic export: --wav <out.wav>, --stems <folder> or --midi <out.mid> is needed\n";
        return 2;
    }
    ExportOptions options;
    options.Master = Has(args, "--master");
    if (!Number(args, "--passes", options.Passes, error) || options.Passes < 1) {
        error << "bitmusic export: --passes needs a whole number from 1\n";
        return 2;
    }
    if (!Number(args, "--bits", options.Bits, error) || (Option(args, "--bits") && options.Bits != 16 && options.Bits != 24)) {
        error << "bitmusic export: --bits is 16 or 24\n";
        return 2;
    }
    if (!Number(args, "--lufs", options.Mastering.Loudness, error) ||
        !Number(args, "--ceiling", options.Mastering.Ceiling, error) ||
        !Number(args, "--compress", options.Mastering.Compress, error))
        return 2;
    const auto song = LoadSong(args[1], error);
    if (!song) return 1;
    if (wav && !wav->empty()) {
        MasterReport report;
        if (!ExportWav(*song, *wav, options, &report)) {
            error << "bitmusic export: cannot write " << *wav << '\n';
            return 1;
        }
        out << "bitmusic: " << *wav << " written\n";
        if (options.Master)
            out << std::format("  mastered: {:.1f} LUFS -> {:.1f} LUFS, true peak {:.1f} dBTP\n", report.LoudnessBefore,
                               report.Loudness, report.TruePeak);
    }
    if (stems && !stems->empty()) {
        const auto files = ExportStems(*song, *stems, options);
        if (files.empty() && Channels(*song) > 0) {
            error << "bitmusic export: cannot write the stems in " << *stems << '\n';
            return 1;
        }
        out << "bitmusic: " << files.size() << " stems written in " << *stems << '\n';
    }
    if (midi && !midi->empty()) {
        if (!ExportMidi(*song, *midi)) {
            error << "bitmusic export: cannot write " << *midi << '\n';
            return 1;
        }
        out << "bitmusic: " << *midi << " written\n";
    }
    return 0;
}

int Info(std::span<const std::string> args, std::ostream& out, std::ostream& error) {
    if (args.size() < 2) {
        error << "bitmusic info: which song?\n";
        return 2;
    }
    const auto song = LoadSong(args[1], error);
    if (!song) return 1;
    const double seconds = song->Duration();
    out << std::format("{}\n  Bpm {}, Rows {} per beat, Beats {} per bar, Volume {}\n", args[1], song->Bpm, song->Rows,
                       song->Beats, song->Volume);
    out << std::format("  Length {}:{:02} ({:.2f} s), Loop {}\n", int(seconds) / 60, int(seconds) % 60, seconds,
                       song->Loop);
    out << std::format("  Channels {}\n  Instruments {}:", Channels(*song), song->Instruments.size());
    for (const auto& [name, instrument] : song->Instruments) out << ' ' << name << " (" << instrument.Wave << ')';
    out << std::format("\n  Patterns {}:", song->Patterns.size());
    for (const auto& [name, pattern] : song->Patterns) out << ' ' << name << " (" << pattern.Length << ')';
    out << "\n  Order:";
    for (std::size_t i = 0; i < song->Order.size(); ++i)
        out << (int(i) == song->Loop ? " |" : " ") << song->Order[i];
    out << '\n';
    return 0;
}

} // namespace

std::optional<int> RunCommand(std::span<const std::string> args, std::ostream& out, std::ostream& error) {
    if (args.empty() || args[0].starts_with("--")) return std::nullopt;
    const std::string& command = args[0];
    if (command == "help" || command == "-h") {
        out << Usage;
        return 0;
    }
    if (command == "version") {
        out << "BitMusic " << BM_APP_VERSION << '\n';
        return 0;
    }
    if (command == "export") return Export(args, out, error);
    if (command == "info") return Info(args, out, error);
    if (command.ends_with(".bitmusic")) return std::nullopt; // the editor opens it
    error << "bitmusic: unknown command '" << command << "'\n\n" << Usage;
    return 2;
}

} // namespace BitMusic
