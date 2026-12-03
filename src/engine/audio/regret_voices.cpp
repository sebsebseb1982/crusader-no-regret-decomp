#include "engine/audio/regret_voices.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

namespace crusader {

namespace {

struct Source {
    int sfx;
    std::uint32_t length;
    std::uint32_t fnv;
};

// The English No Regret 1.06 SOUND.FLX.
constexpr std::array<Source, 6> kSources = {{{0x171, 30861, 0x01A8B888},
                                              {0x17A, 24468, 0x96294757},
                                              {0x17E, 36643, 0xEBF29F5F},
                                              {0x18B, 23666, 0xD07A2D53},
                                              {0x1A1, 10989, 0xA3F540F1},
                                              {0x1A2, 14484, 0xB62AB63F}}};

struct Cut {
    int sfx;
    double from, to;  // seconds
    double gain;
};

constexpr std::array<Cut, 5> kEnhancements = {{{0x17E, 1.12, 1.31, 1.0},
                                                {0x18B, 0.76, 0.82, 1.0},
                                                {0x17A, 0.65, 0.95, 1.1},
                                                {0x1A2, 0.67, 0.90, 1.0},
                                                {0x171, 1.03, 1.21, 0.9}}};

constexpr int kMainMenu = 0x1A1;
constexpr double kLevelFrom = 0.08, kLevelTo = 0.65;  // the voiced part of "Main Menu"
constexpr int kSnap = static_cast<int>(0.010 * kRegretVoiceRate);
constexpr int kFade = static_cast<int>(0.010 * kRegretVoiceRate);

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
double rms(const float* x, std::size_t n) {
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
    for (const Cut& c : kEnhancements) {
        const Pcm x = to_float(flex.sample(c.sfx)->pcm);
        const std::size_t from = snap(x, c.from), to = snap(x, c.to);
        Pcm piece(x.begin() + static_cast<std::ptrdiff_t>(from), x.begin() + static_cast<std::ptrdiff_t>(to));
        const double scale = level / rms(piece.data(), piece.size()) * c.gain;
        for (float& v : piece) v = static_cast<float>(v * scale);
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
