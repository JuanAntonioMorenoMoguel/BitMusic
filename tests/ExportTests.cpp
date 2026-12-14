#include "TestMain.h"

#include <BitMusic/Cli.h>
#include <BitMusic/Edit.h>
#include <BitMusic/Master.h>
#include <BitMusic/Midi.h>
#include <BitMusic/Wav.h>

#include <BitMotor/Core/Files.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <sstream>

using namespace BitMusic;

namespace {

constexpr double Pi = 3.14159265358979323846;

std::uint32_t Read32(const std::vector<std::uint8_t>& b, std::size_t at) {
    return std::uint32_t(b[at]) | std::uint32_t(b[at + 1]) << 8 | std::uint32_t(b[at + 2]) << 16 |
           std::uint32_t(b[at + 3]) << 24;
}

// A few bars of a lead and a bass, with a chord.
Song Tune() {
    Song song;
    AddInstrument(song, "lead");
    Instrument bass;
    bass.Wave = "triangle";
    AddInstrument(song, "bass", bass);
    const std::string a = AddPattern(song, "a");
    AddChannel(song, "lead");
    AddChannel(song, "bass");
    SetNote(song.Patterns[a], 0, 0, "C4+E4+G4");
    SetNote(song.Patterns[a], 0, 8, "D4:0.5");
    SetNote(song.Patterns[a], 0, 12, "off");
    SetNote(song.Patterns[a], 1, 0, "C2");
    SetNote(song.Patterns[a], 1, 8, "G1");
    InsertOrder(song, 0, a);
    InsertOrder(song, 1, a);
    song.Loop = -1;
    return song;
}

std::vector<float> Sine(double hz, double amplitude, double seconds, double phase = 0) {
    std::vector<float> out(std::size_t(seconds * 48000) * 2);
    for (std::size_t i = 0; i < out.size() / 2; ++i)
        out[2 * i] = out[2 * i + 1] = float(amplitude * std::sin(2 * Pi * hz * double(i) / 48000 + phase));
    return out;
}

std::optional<int> Run(std::vector<std::string> args) {
    std::ostringstream out, error;
    return RunCommand(args, out, error);
}

} // namespace

TEST(LoudnessAndTruePeakAreMeasured) {
    // A 1 kHz sine at -20 dBFS in both sides is -20 LUFS (BS.1770's reference, within the K-filter's 0.7 dB).
    CHECK_NEAR(Loudness(Sine(1000, 0.1, 3)), -20.0, 0.8);
    // Twice as loud: 6 dB more.
    CHECK_NEAR(Loudness(Sine(1000, 0.2, 3)) - Loudness(Sine(1000, 0.1, 3)), 6.02, 0.05);
    // Silence.
    CHECK(Loudness(std::vector<float>(96000, 0.0f)) < -69);
    // A sine at a quarter of the rate, sampled at 45 degrees: the samples are at -3 dB, its true peak at 0.
    const std::vector<float> quarter = Sine(12000, 1.0, 0.1, Pi / 4);
    CHECK_NEAR(TruePeak(quarter), 0.0, 0.3);
}

TEST(MasterReachesTheLoudnessUnderTheCeiling) {
    const std::vector<float> raw = Tune().Render(3);
    MasterReport report;
    const std::vector<float> mastered = Master(raw, {}, &report);
    CHECK(mastered.size() == raw.size());
    CHECK_NEAR(Loudness(mastered), -14.0, 0.2);
    CHECK_NEAR(report.Loudness, Loudness(mastered), 1e-9);
    CHECK(TruePeak(mastered) <= -0.95);
    CHECK_NEAR(report.LoudnessBefore, Loudness(raw), 1e-9);
    // Another target, no compression.
    const std::vector<float> quiet = Master(raw, {.Loudness = -18, .Ceiling = -2, .Compress = 0});
    CHECK_NEAR(Loudness(quiet), -18.0, 0.2);
    CHECK(TruePeak(quiet) <= -1.95);
    // The same input, the same output.
    CHECK(Master(raw) == Master(raw));
    // Silence stays silence.
    const std::vector<float> silence(9600, 0.0f);
    CHECK(Master(silence) == silence);
}

TEST(WavIn24BitsWithDither) {
    const std::vector<float> samples = {0, 0, 1, -1, 0.5f, -0.25f};
    const auto bytes = EncodeWav(samples, 48000, 24);
    REQUIRE(bytes.size() == 44 + 18);
    CHECK(Read32(bytes, 28) == 48000 * 6); // bytes per second
    CHECK((bytes[32] | bytes[33] << 8) == 6);
    CHECK((bytes[34] | bytes[35] << 8) == 24);
    auto sample = [&](std::size_t i) {
        const std::size_t at = 44 + 3 * i;
        std::int32_t v = bytes[at] | bytes[at + 1] << 8 | bytes[at + 2] << 16;
        return v & 0x800000 ? v - 0x1000000 : v;
    };
    CHECK(sample(2) == 8388607);
    CHECK(sample(3) == -8388607);
    CHECK(sample(4) == 4194304);
    // Dither moves the values by at most one step, and always the same way.
    const auto dithered = EncodeWav(samples, 48000, 16, true);
    CHECK(dithered == EncodeWav(samples, 48000, 16, true));
    CHECK(dithered.size() == 44 + 12);
}

TEST(SongsExportMasteredAndInStems) {
    const auto folder = std::filesystem::temp_directory_path() / "BitMusicTests" / "Export";
    const Song song = Tune();
    MasterReport report;
    REQUIRE(ExportWav(song, folder / "master.wav", ExportOptions{.Master = true}, &report));
    const auto master = BitMotor::Files::ReadBytes(folder / "master.wav");
    REQUIRE(master.has_value());
    CHECK((master->at(34) | master->at(35) << 8) == 24);
    CHECK_NEAR(report.Loudness, -14.0, 0.2);

    const auto stems = ExportStems(song, folder / "stems");
    REQUIRE(stems.size() == 2);
    CHECK(stems[0].filename() == "01 lead.wav");
    CHECK(stems[1].filename() == "02 bass.wav");
    // Each stem is its channel alone: together they are the song.
    const std::vector<float> all = song.Render(), lead = song.Render(1, ~std::uint64_t(1)),
                             bass = song.Render(1, ~std::uint64_t(2));
    float worst = 0;
    for (std::size_t i = 0; i < all.size(); ++i)
        worst = std::max(worst, std::abs(all[i] - (i < lead.size() ? lead[i] : 0.0f) - (i < bass.size() ? bass[i] : 0.0f)));
    CHECK(worst < 1e-5f);
    std::filesystem::remove_all(folder);
}

TEST(SongsExportToMidi) {
    const std::vector<std::uint8_t> midi = EncodeMidi(Tune());
    REQUIRE(midi.size() > 14);
    CHECK(std::memcmp(midi.data(), "MThd", 4) == 0);
    CHECK(midi[9] == 1);                       // format 1
    CHECK((midi[10] << 8 | midi[11]) == 3);    // tempo + 2 channels
    CHECK((midi[12] << 8 | midi[13]) == 480);  // ticks per beat
    // Note-ons on MIDI channel 0: C4, E4, G4 (the chord) and D4, twice.
    int ons = 0, offs = 0;
    for (std::size_t i = 0; i + 2 < midi.size(); ++i) {
        if (midi[i] == 0x90 && midi[i + 2] > 0 && (midi[i + 1] == 60 || midi[i + 1] == 64 || midi[i + 1] == 67 || midi[i + 1] == 62)) ++ons;
        if (midi[i] == 0x80 && (midi[i + 1] == 60 || midi[i + 1] == 64 || midi[i + 1] == 67 || midi[i + 1] == 62)) ++offs;
    }
    CHECK(ons == 8);
    CHECK(offs == 8);
    // The tempo: 120 bpm is 500000 microseconds per beat.
    const std::uint8_t tempo[] = {0xFF, 0x51, 0x03, 0x07, 0xA1, 0x20};
    CHECK(std::search(midi.begin(), midi.end(), std::begin(tempo), std::end(tempo)) != midi.end());
}

TEST(TheCommandLineExportsEverything) {
    const auto folder = std::filesystem::temp_directory_path() / "BitMusicTests" / "Cli";
    const std::string demo = std::string(BM_SOURCE_DIR) + "/assets/examples/demo.bitmusic";
    CHECK(Run({"export", demo, "--wav", (folder / "m.wav").string(), "--master", "--lufs", "-16"}) == 0);
    CHECK(Run({"export", demo, "--midi", (folder / "m.mid").string(), "--stems", (folder / "stems").string()}) == 0);
    CHECK(std::filesystem::exists(folder / "m.wav"));
    CHECK(std::filesystem::exists(folder / "m.mid"));
    CHECK(!std::filesystem::is_empty(folder / "stems"));
    CHECK(Run({"export", demo, "--wav", "x.wav", "--bits", "8"}) == 2);
    CHECK(Run({"export", demo, "--wav", "x.wav", "--lufs", "loud"}) == 2);
    CHECK(Run({"export", demo, "--master"}) == 2); // nothing to write
    std::filesystem::remove_all(folder);
}
