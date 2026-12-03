#include "engine/audio/regret_voices.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <optional>

namespace crusader {

namespace {

struct Source {
    int sfx;
    std::uint32_t length;
    std::uint32_t fnv;
};

// The English No Regret 1.06 SOUND.FLX.
constexpr std::array<Source, 7> kSources = {{{0x17A, 24468, 0x96294757},
                                              {0x17E, 36643, 0xEBF29F5F},
                                              {0x17F, 37503, 0x5A6CA965},
                                              {0x180, 20351, 0x2697E44C},
                                              {0x18B, 23666, 0xD07A2D53},
                                              {0x1A1, 10989, 0xA3F540F1},
                                              {0x1A2, 14484, 0xB62AB63F}}};

struct Cut {
    int sfx;
    double from, to;  // seconds
    double gain;
    double pitch_from = 0, pitch_to = 0;  // pitch ratio at the start and the end, 0: kept
};

constexpr std::array<Cut, 6> kEnhancementsMenu = {{{0x17E, 1.12, 1.31, 1.0},
                                                    {0x18B, 0.76, 0.82, 1.0},
                                                    {0x17A, 0.65, 0.95, 1.1},
                                                    {0x17F, 2.54, 2.74, 0.9, 0.76, 0.70},
                                                    {0x180, 1.43, 1.60, 1.0},
                                                    {0x1A2, 0.65, 1.30, 1.0}}};

constexpr int kMainMenu = 0x1A1;
constexpr double kLevelFrom = 0.08, kLevelTo = 0.65;  // the voiced part of "Main Menu"
constexpr int kSnap = static_cast<int>(0.010 * kRegretVoiceRate);
constexpr int kFade = static_cast<int>(0.010 * kRegretVoiceRate);
// TD-PSOLA: pitch read on 30 ms, between 70 and 300 Hz; 8 ms steps where unvoiced.
constexpr int kPitchWindow = static_cast<int>(0.03 * kRegretVoiceRate);
constexpr int kShortestPeriod = kRegretVoiceRate / 300, kLongestPeriod = kRegretVoiceRate / 70;
constexpr int kUnvoicedStep = static_cast<int>(0.008 * kRegretVoiceRate);

using Pcm = std::vector<float>;

// @orig none: port addition
std::uint32_t fnv1a(std::span<const std::int8_t> pcm) {
    std::uint32_t h = 0x811C9DC5;
    for (const std::int8_t s : pcm) h = (h ^ static_cast<std::uint8_t>(s)) * 0x01000193;
    return h;
}

// @orig none: port addition
Pcm to_float(std::span<const std::int8_t> pcm) {
    Pcm x(pcm.size());
    for (std::size_t i = 0; i < pcm.size(); ++i) x[i] = static_cast<float>(pcm[i]) / 128.0f;
    return x;
}

// @orig none: port addition
template <typename T>
double rms(const T* x, std::size_t n) {
    double sum = 0;
    for (std::size_t i = 0; i < n; ++i) sum += static_cast<double>(x[i]) * x[i];
    return std::sqrt(n ? sum / static_cast<double>(n) : 0.0) + 1e-6;
}

// The quietest sample within kSnap of `seconds`.
// @orig none: port addition
std::size_t snap(const Pcm& x, double seconds) {
    const int i = static_cast<int>(seconds * kRegretVoiceRate);
    const int lo = std::max(i - kSnap, 1);
    const int hi = std::min(i + kSnap, static_cast<int>(x.size()) - 1);
    int best = lo;
    for (int j = lo; j < hi; ++j) {
        if (std::abs(x[static_cast<std::size_t>(j)]) < std::abs(x[static_cast<std::size_t>(best)])) best = j;
    }
    return static_cast<std::size_t>(best);
}

// The period (in samples) around `i` by autocorrelation, none where unvoiced.
// @orig none: port addition
std::optional<int> period_at(const Pcm& x, int i) {
    const int a = std::max(0, i - kPitchWindow / 2);
    const int b = std::min(static_cast<int>(x.size()), i + kPitchWindow / 2);
    const int n = b - a;
    if (n < kPitchWindow / 2) return std::nullopt;
    std::vector<double> f(x.begin() + a, x.begin() + b);
    double mean = 0;
    for (const double v : f) mean += v;
    mean /= n;
    for (double& v : f) v -= mean;
    if (rms(f.data(), f.size()) < 0.02) return std::nullopt;
    const auto ac = [&](int k) {
        double s = 0;
        for (int j = 0; j + k < n; ++j) s += f[static_cast<std::size_t>(j)] * f[static_cast<std::size_t>(j + k)];
        return s;
    };
    int best = kShortestPeriod;
    double best_ac = ac(best);
    for (int k = kShortestPeriod + 1; k < std::min(kLongestPeriod, n - 1); ++k) {
        if (const double v = ac(k); v > best_ac) best = k, best_ac = v;
    }
    if (best_ac > 0.4 * ac(0)) return best;
    return std::nullopt;
}

// TD-PSOLA: the pitch times `ratio(u)` (u from 0 to 1 along the piece), the
// length and the timbre kept. Each period is a grain of two periods under a
// Hann window, laid again every period / ratio.
// @orig none: port addition
template <typename Ratio>
Pcm shift_pitch(const Pcm& x, Ratio ratio) {
    struct Mark {
        int centre, period;
        bool voiced;
    };
    const int size = static_cast<int>(x.size());
    std::vector<Mark> marks;
    for (int i = 0; i < size;) {
        const std::optional<int> period = period_at(x, i);
        if (!period) {
            marks.push_back({i, kUnvoicedStep, false});
            i += kUnvoicedStep;
            continue;
        }
        int peak = i;
        if (i + *period <= size) {
            for (int j = i; j < i + *period; ++j) {
                if (std::abs(x[static_cast<std::size_t>(j)]) > std::abs(x[static_cast<std::size_t>(peak)])) peak = j;
            }
        }
        marks.push_back({peak, *period, true});
        i = peak + *period;
    }
    std::vector<double> out(x.size() + kRegretVoiceRate / 20), weight(out.size());
    for (double t = marks.front().centre; t < size;) {
        const Mark* m = &marks.front();
        for (const Mark& k : marks) {
            if (std::abs(k.centre - t) < std::abs(m->centre - t)) m = &k;
        }
        const double r = m->voiced ? ratio(t / size) : 1.0;
        const int g0 = std::max(m->centre - m->period, 0), g1 = std::min(m->centre + m->period, size);
        const int len = g1 - g0;
        const int start = static_cast<int>(t) - (m->centre - g0);
        if (start >= 0) {
            for (int k = 0; k < len; ++k) {
                const double w = len == 1 ? 1.0 : 0.5 - 0.5 * std::cos(2 * std::numbers::pi * k / (len - 1));
                out[static_cast<std::size_t>(start + k)] += x[static_cast<std::size_t>(g0 + k)] * w;
                weight[static_cast<std::size_t>(start + k)] += w;
            }
        }
        t += m->period / r;
    }
    Pcm y(x.size());
    for (std::size_t i = 0; i < y.size(); ++i) y[i] = static_cast<float>(out[i] / std::max(weight[i], 1.0));
    return y;
}

// @orig none: port addition
void cross_fade(Pcm& out, const Pcm& piece) {
    const std::size_t n = kFade;
    if (out.size() <= n || piece.size() <= n) {
        out.insert(out.end(), piece.begin(), piece.end());
        return;
    }
    const std::size_t base = out.size() - n;
    for (std::size_t k = 0; k < n; ++k) {
        const float r = static_cast<float>(k) / static_cast<float>(n - 1);
        out[base + k] = out[base + k] * (1 - r) + piece[k] * r;
    }
    out.insert(out.end(), piece.begin() + static_cast<std::ptrdiff_t>(n), piece.end());
}

}  // namespace

// @orig none: port addition
std::vector<std::int8_t> enhancements_voice_pcm(const SoundFlex& flex) {
    for (const Source& s : kSources) {
        const auto sample = flex.sample(s.sfx);
        if (!sample || sample->rate != kRegretVoiceRate || sample->pcm.size() != s.length || fnv1a(sample->pcm) != s.fnv) {
            return {};
        }
    }
    const Pcm menu = to_float(flex.sample(kMainMenu)->pcm);
    const auto level_from = static_cast<std::size_t>(kLevelFrom * kRegretVoiceRate);
    const auto level_to = static_cast<std::size_t>(kLevelTo * kRegretVoiceRate);
    const double level = rms(menu.data() + level_from, level_to - level_from);

    Pcm out;
    for (const Cut& c : kEnhancementsMenu) {
        const Pcm x = to_float(flex.sample(c.sfx)->pcm);
        const std::size_t from = snap(x, c.from), to = snap(x, c.to);
        Pcm piece(x.begin() + static_cast<std::ptrdiff_t>(from), x.begin() + static_cast<std::ptrdiff_t>(to));
        const double scale = level / rms(piece.data(), piece.size()) * c.gain;
        for (float& v : piece) v = static_cast<float>(v * scale);
        if (c.pitch_from != 0) {
            piece = shift_pitch(piece, [&c](double u) { return c.pitch_from + (c.pitch_to - c.pitch_from) * u; });
        }
        cross_fade(out, piece);
    }
    std::vector<std::int8_t> pcm(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        const float v = std::clamp(out[i], -1.0f, 127.0f / 128.0f);
        pcm[i] = static_cast<std::int8_t>(std::nearbyint(v * 128.0f));
    }
    return pcm;
}

}  // namespace crusader
