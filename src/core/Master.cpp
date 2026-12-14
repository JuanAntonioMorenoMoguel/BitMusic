#include "BitMusic/Master.h"

#include <algorithm>
#include <cmath>
#include <deque>

namespace BitMusic {

namespace {

constexpr double Rate = 48000;
constexpr double Pi = 3.14159265358979323846;

// A second-order filter (direct form I) over one side of interleaved stereo.
struct Biquad {
    double B0 = 1, B1 = 0, B2 = 0, A1 = 0, A2 = 0;
    double X1 = 0, X2 = 0, Y1 = 0, Y2 = 0;
    double operator()(double x) {
        const double y = B0 * x + B1 * X1 + B2 * X2 - A1 * Y1 - A2 * Y2;
        X2 = X1;
        X1 = x;
        Y2 = Y1;
        Y1 = y;
        return y;
    }
};

// A Butterworth high-pass at `hz` (RBJ cookbook): takes away DC and rumble nobody hears.
Biquad HighPass(double hz) {
    const double w = 2 * Pi * hz / Rate, alpha = std::sin(w) / (2 * std::sqrt(0.5)), c = std::cos(w);
    const double a0 = 1 + alpha;
    Biquad f;
    f.B0 = (1 + c) / 2 / a0;
    f.B1 = -(1 + c) / a0;
    f.B2 = (1 + c) / 2 / a0;
    f.A1 = -2 * c / a0;
    f.A2 = (1 - alpha) / a0;
    return f;
}

double ToDb(double linear) { return 20 * std::log10(std::max(linear, 1e-10)); }
double FromDb(double db) { return std::pow(10.0, db / 20); }

std::vector<float> Scaled(std::span<const float> stereo, double gain) {
    std::vector<float> out(stereo.size());
    for (std::size_t i = 0; i < stereo.size(); ++i) out[i] = float(stereo[i] * gain);
    return out;
}

// Glue compression: a stereo-linked RMS detector over `thresholdDb`, soft knee, smooth gain.
void Compress(std::vector<float>& x, float amount) {
    if (amount <= 0) return;
    const double ratio = 1 + 3 * std::clamp(double(amount), 0.0, 1.0), threshold = -20, knee = 6;
    const double detectAttack = 1 - std::exp(-1 / (0.010 * Rate)), detectRelease = 1 - std::exp(-1 / (0.150 * Rate));
    const double gainAttack = 1 - std::exp(-1 / (0.005 * Rate)), gainRelease = 1 - std::exp(-1 / (0.200 * Rate));
    double power = 0, gain = 0;
    for (std::size_t i = 0; i + 1 < x.size(); i += 2) {
        const double p = std::max(double(x[i]) * x[i], double(x[i + 1]) * x[i + 1]);
        power += (p - power) * (p > power ? detectAttack : detectRelease);
        const double level = 10 * std::log10(power + 1e-12), over = level - threshold;
        double reduction = 0;
        if (over >= knee / 2)
            reduction = over * (1 / ratio - 1);
        else if (over > -knee / 2)
            reduction = (1 / ratio - 1) * (over + knee / 2) * (over + knee / 2) / (2 * knee);
        gain += (reduction - gain) * (reduction < gain ? gainAttack : gainRelease);
        const double g = FromDb(gain);
        x[i] = float(x[i] * g);
        x[i + 1] = float(x[i + 1] * g);
    }
}

// A look-ahead brickwall limiter: no sample goes over `ceiling` (linear). The gain is the minimum the next
// `look` samples need, averaged over `look` samples (so it is never late for a peak), with a smooth release.
std::vector<float> Limit(std::span<const float> x, double gainIn, double ceiling) {
    const std::size_t frames = x.size() / 2, look = 240; // 5 ms
    std::vector<double> need(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const double peak = std::max(std::abs(x[2 * i]), std::abs(x[2 * i + 1])) * gainIn;
        need[i] = peak > ceiling ? ceiling / peak : 1.0;
    }
    // The minimum over [i, i + look).
    std::vector<double> lowest(frames);
    std::deque<std::size_t> window;
    for (std::size_t j = frames + look; j-- > 0;) {
        if (j < frames) {
            while (!window.empty() && need[window.back()] >= need[j]) window.pop_back();
            window.push_back(j);
        }
        while (!window.empty() && window.front() >= j + look) window.pop_front();
        if (j < frames) lowest[j] = window.empty() ? 1.0 : need[window.front()];
    }
    const double release = 1 - std::exp(-1 / (0.080 * Rate));
    std::vector<float> out(x.size());
    double sum = 0, gain = 1;
    for (std::size_t i = 0; i < frames; ++i) {
        sum += lowest[i];
        if (i >= look) sum -= lowest[i - look];
        const double smooth = sum / double(std::min(i + 1, look));
        const double target = std::min(smooth, lowest[i]);
        gain = target < gain ? target : gain + (target - gain) * release;
        for (int c = 0; c < 2; ++c) {
            const double s = x[2 * i + std::size_t(c)] * gainIn * gain;
            out[2 * i + std::size_t(c)] = float(std::clamp(s, -ceiling, ceiling));
        }
    }
    return out;
}

} // namespace

double Loudness(std::span<const float> stereo) {
    // K-weighting at 48000 Hz (ITU-R BS.1770-4): a high shelf, then a high-pass.
    const std::size_t frames = stereo.size() / 2;
    std::vector<double> squares(frames);
    for (int c = 0; c < 2; ++c) {
        Biquad shelf{1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585};
        Biquad high{1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621};
        for (std::size_t i = 0; i < frames; ++i) {
            const double y = high(shelf(stereo[2 * i + std::size_t(c)]));
            squares[i] += y * y;
        }
    }
    // Blocks of 400 ms every 100 ms, gated at -70 LUFS and then at 10 LU under the mean.
    const std::size_t block = 19200, step = 4800;
    std::vector<double> blocks;
    if (frames < block) {
        double total = 0;
        for (double s : squares) total += s;
        if (frames > 0) blocks.push_back(total / double(frames));
    } else {
        double total = 0;
        for (std::size_t i = 0; i < block; ++i) total += squares[i];
        for (std::size_t start = 0;; start += step) {
            blocks.push_back(total / double(block));
            if (start + step + block > frames) break;
            for (std::size_t i = start; i < start + step; ++i) total -= squares[i];
            for (std::size_t i = start + block; i < start + block + step; ++i) total += squares[i];
        }
    }
    auto loudness = [](double meanSquare) { return -0.691 + 10 * std::log10(std::max(meanSquare, 1e-20)); };
    auto gated = [&](double gate) {
        double total = 0;
        int count = 0;
        for (double z : blocks) {
            if (loudness(z) > gate) {
                total += z;
                ++count;
            }
        }
        return count ? total / count : 0.0;
    };
    const double absolute = gated(-70);
    if (absolute <= 0) return -200;
    return loudness(gated(std::max(-70.0, loudness(absolute) - 10)));
}

double TruePeak(std::span<const float> stereo) {
    // 4x oversampling with a Hann-windowed sinc of 12 taps on each side.
    constexpr int Taps = 12, Factor = 4;
    double kernel[Factor][2 * Taps];
    for (int phase = 0; phase < Factor; ++phase)
        for (int k = 0; k < 2 * Taps; ++k) {
            const double t = double(k - Taps + 1) - double(phase) / Factor;
            const double sinc = t == 0 ? 1.0 : std::sin(Pi * t) / (Pi * t);
            const double window = 0.5 + 0.5 * std::cos(Pi * t / (Taps + 1));
            kernel[phase][k] = sinc * window;
        }
    const std::ptrdiff_t frames = std::ptrdiff_t(stereo.size() / 2);
    double peak = 0;
    for (int c = 0; c < 2; ++c)
        for (std::ptrdiff_t i = 0; i < frames; ++i) {
            peak = std::max(peak, double(std::abs(stereo[std::size_t(2 * i + c)])));
            for (int phase = 1; phase < Factor; ++phase) {
                double s = 0;
                for (int k = 0; k < 2 * Taps; ++k) {
                    const std::ptrdiff_t at = i + k - Taps + 1;
                    if (at >= 0 && at < frames) s += kernel[phase][k] * stereo[std::size_t(2 * at + c)];
                }
                peak = std::max(peak, std::abs(s));
            }
        }
    return peak > 0 ? ToDb(peak) : -200;
}

std::vector<float> Master(std::span<const float> stereo, const MasterOptions& options, MasterReport* report) {
    MasterReport result;
    result.LoudnessBefore = Loudness(stereo);
    if (result.LoudnessBefore <= -70) { // silence: nothing to master
        if (report) *report = {result.LoudnessBefore, result.LoudnessBefore, TruePeak(stereo), 0};
        return {stereo.begin(), stereo.end()};
    }
    // Rumble away, then level it at -18 LUFS for the compressor.
    std::vector<float> x(stereo.begin(), stereo.end());
    Biquad left = HighPass(20), right = HighPass(20);
    for (std::size_t i = 0; i + 1 < x.size(); i += 2) {
        x[i] = float(left(x[i]));
        x[i + 1] = float(right(x[i + 1]));
    }
    const double level = -18 - result.LoudnessBefore;
    x = Scaled(x, FromDb(level));
    Compress(x, options.Compress);
    // The loudness, through the limiter: the limiter takes some of it, so it is measured again.
    const double start = Loudness(x);
    double gain = options.Loudness - start;
    double ceiling = FromDb(options.Ceiling - 0.3);
    std::vector<float> out;
    for (int tries = 0; tries < 6; ++tries) {
        out = Limit(x, FromDb(gain), ceiling);
        result.Loudness = Loudness(out);
        result.TruePeak = TruePeak(out);
        const double missing = options.Loudness - result.Loudness;
        const double over = result.TruePeak - options.Ceiling;
        if (over > 0) {
            ceiling *= FromDb(-over - 0.05);
            continue;
        }
        if (std::abs(missing) < 0.05) break;
        gain += missing;
    }
    result.Gain = level + gain;
    if (report) *report = result;
    return out;
}

} // namespace BitMusic
