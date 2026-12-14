#include "BitMusic/Midi.h"

#include "BitMusic/Edit.h"

#include <BitMotor/Core/Files.h>

#include <algorithm>
#include <cmath>
#include <string_view>

namespace BitMusic {

namespace {

constexpr int Division = 480;

void Put(std::vector<std::uint8_t>& bytes, std::uint32_t value, int size) {
    for (int i = size - 1; i >= 0; --i) bytes.push_back(std::uint8_t((value >> (8 * i)) & 0xFF));
}

void Put(std::vector<std::uint8_t>& bytes, std::string_view text) { bytes.insert(bytes.end(), text.begin(), text.end()); }

// A variable-length quantity: 7 bits per byte, the high bit set on all but the last.
void PutVariable(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    std::uint8_t groups[5];
    int count = 0;
    do {
        groups[count++] = std::uint8_t(value & 0x7F);
        value >>= 7;
    } while (value > 0);
    while (count-- > 0) bytes.push_back(std::uint8_t(groups[count] | (count > 0 ? 0x80 : 0)));
}

// One track's events with absolute times, written with the time since the one before.
struct Track {
    std::vector<std::uint8_t> Bytes;
    std::uint32_t Last = 0;
    void At(std::uint32_t tick) {
        PutVariable(Bytes, tick - Last);
        Last = tick;
    }
    void Meta(std::uint32_t tick, std::uint8_t type, std::string_view data) {
        At(tick);
        Bytes.push_back(0xFF);
        Bytes.push_back(type);
        PutVariable(Bytes, std::uint32_t(data.size()));
        Put(Bytes, data);
    }
    void Event(std::uint32_t tick, std::uint8_t status, std::uint8_t a, std::uint8_t b) {
        At(tick);
        Bytes.push_back(status);
        Bytes.push_back(a);
        Bytes.push_back(b);
    }
    void End(std::uint32_t tick) { Meta(tick, 0x2F, {}); }
};

void PutTrack(std::vector<std::uint8_t>& file, const Track& track) {
    Put(file, "MTrk");
    Put(file, std::uint32_t(track.Bytes.size()), 4);
    file.insert(file.end(), track.Bytes.begin(), track.Bytes.end());
}

} // namespace

std::vector<std::uint8_t> EncodeMidi(const BitMotor::Song& song) {
    const int channels = Channels(song);
    const int rows = std::max(1, song.Rows);
    auto tickOf = [&](long long row) { return std::uint32_t(std::llround(double(row) * Division / rows)); };

    // The tempo track.
    Track tempo;
    const auto micros = std::uint32_t(std::llround(60000000.0 / std::max(1.0f, song.Bpm)));
    const std::string tempoData{char((micros >> 16) & 0xFF), char((micros >> 8) & 0xFF), char(micros & 0xFF)};
    tempo.Meta(0, 0x51, tempoData);
    const int beats = std::clamp(song.Beats, 1, 255);
    tempo.Meta(0, 0x58, std::string{char(beats), char(2), char(24), char(8)});

    // MIDI channels: noise instruments on the drums (9), the others in turn, skipping 9.
    std::vector<Track> tracks(static_cast<std::size_t>(channels));
    std::vector<int> midiChannel(static_cast<std::size_t>(channels));
    int next = 0;
    for (int c = 0; c < channels; ++c) {
        const std::string name = ChannelInstrument(song, c);
        auto found = song.Instruments.find(name);
        const bool drums = found != song.Instruments.end() && found->second.Wave == "noise";
        if (drums) {
            midiChannel[std::size_t(c)] = 9;
        } else {
            if (next == 9) ++next;
            midiChannel[std::size_t(c)] = next % 16;
            next = (next + 1) % 16;
        }
        tracks[std::size_t(c)].Meta(0, 0x03, name.empty() ? std::string("channel") : name);
    }

    // The notes, one pass through Order.
    std::vector<std::vector<int>> sounding(static_cast<std::size_t>(channels));
    auto stop = [&](int c, std::uint32_t tick) {
        for (int note : sounding[std::size_t(c)])
            tracks[std::size_t(c)].Event(tick, std::uint8_t(0x80 | midiChannel[std::size_t(c)]), std::uint8_t(note), 0);
        sounding[std::size_t(c)].clear();
    };
    long long row = 0;
    for (const std::string& id : song.Order) {
        auto pattern = song.Patterns.find(id);
        if (pattern == song.Patterns.end()) continue;
        for (int r = 0; r < std::max(0, pattern->second.Length); ++r, ++row) {
            const std::uint32_t tick = tickOf(row);
            for (int c = 0; c < channels && c < int(pattern->second.Tracks.size()); ++c) {
                const BitMotor::SongTrack& track = pattern->second.Tracks[std::size_t(c)];
                if (std::size_t(r) >= track.Notes.size()) continue;
                const auto entry = BitMotor::NoteEntry::Parse(track.Notes[std::size_t(r)]);
                if (!entry || entry->Type == BitMotor::NoteEntry::Kind::Keep) continue;
                stop(c, tick);
                if (entry->Type != BitMotor::NoteEntry::Kind::On) continue;
                float transpose = 0;
                if (auto instrument = song.Instruments.find(track.Instrument); instrument != song.Instruments.end())
                    transpose = instrument->second.Transpose;
                const auto velocity = std::uint8_t(std::clamp<long>(std::lround(entry->Volume * 100), 1, 127));
                std::vector<float> notes{entry->Note};
                notes.insert(notes.end(), entry->Chord.begin(), entry->Chord.end());
                for (float n : notes) {
                    const int note = int(std::clamp<long>(std::lround(n + transpose), 0, 127));
                    if (std::find(sounding[std::size_t(c)].begin(), sounding[std::size_t(c)].end(), note) !=
                        sounding[std::size_t(c)].end())
                        continue;
                    tracks[std::size_t(c)].Event(tick, std::uint8_t(0x90 | midiChannel[std::size_t(c)]),
                                                 std::uint8_t(note), velocity);
                    sounding[std::size_t(c)].push_back(note);
                }
            }
        }
    }
    const std::uint32_t end = tickOf(row);
    for (int c = 0; c < channels; ++c) {
        stop(c, end);
        tracks[std::size_t(c)].End(end);
    }
    tempo.End(end);

    std::vector<std::uint8_t> file;
    Put(file, "MThd");
    Put(file, 6, 4);
    Put(file, 1, 2); // format 1: tracks that play together
    Put(file, std::uint32_t(1 + channels), 2);
    Put(file, Division, 2);
    PutTrack(file, tempo);
    for (const Track& track : tracks) PutTrack(file, track);
    return file;
}

bool ExportMidi(const BitMotor::Song& song, const std::filesystem::path& path) {
    return BitMotor::Files::WriteBytes(std::filesystem::absolute(path), EncodeMidi(song));
}

} // namespace BitMusic
