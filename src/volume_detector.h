#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace pods {
constexpr int ms = 48, length = 12 * ms, lag = ms;
using Wave = std::array<float, length>;
struct Edge {
    int64_t time{};
    float peak{}, shift{};
    std::array<float, length + 2 * lag> wave{};
};
struct Pattern {
    Wave wave{};
    float level{}, shift{};
};
struct Profile {
    uint32_t version = 0x45505201;
    Pattern up, upRelease, down, downRelease;
    bool valid() const {
        if (version != 0x45505201 || !(up.level > down.level * 3))
            return false;
        for (auto p : {&up, &upRelease, &down, &downRelease}) {
            double power = 0;
            for (float x : p->wave)
                power += x * x;
            if (!(power > 0.99 && power < 1.01 && p->level > 0 && p->level < 65536 &&
                  std::isfinite(p->shift)))
                return false;
        }
        return true;
    }
};

// Stereo 48 kHz PCM input, one channel. Butterworth low-pass, 2 kHz.
struct FrontEnd {
    std::array<float, 2048> ring{};
    double z1{}, z2{};
    int64_t clock{}, pos{};
    float peak{};
    static constexpr float threshold = 30.f;
    float at(int64_t i) const { return ring[i & 2047]; }
    template <class F> void push(float sample, F &&emit, float trigger = threshold) {
        double v = 0.01440144035 * sample + z1;
        z1 = 0.02880288069 * sample + 1.632993162 * v + z2;
        z2 = 0.01440144035 * sample - 0.6905989232 * v;
        float value = static_cast<float>(v);
        ring[clock & 2047] = value;
        if (clock >= 20 * ms && std::abs(value) > std::max(trigger, std::abs(peak))) {
            peak = value;
            pos = clock;
        }
        if (peak && clock - pos >= 12 * ms) {
            Edge edge{};
            edge.time = pos;
            float base = 0;
            for (int i = -20 * ms; i < -2 * ms; i++)
                base += at(pos + i);
            base /= 18 * ms;
            edge.peak = peak - base;
            for (int i = 0; i < length + 2 * lag; i++)
                edge.wave[i] = at(pos + i - 2 * ms) - base;
            for (int i = 3 * ms; i < 8 * ms; i++)
                edge.shift += at(pos + i) - base;
            edge.shift /= 5 * ms;
            peak = 0;
            emit(edge);
        }
        ++clock;
    }
};

struct Match {
    float score = -1;
    int offset = lag;
};
inline Match match(const Edge &edge, const Pattern &pattern) {
    Match best;
    for (int start = 0; start <= lag * 2; start++) {
        double dot = 0, power = 0;
        for (int i = 0; i < length; i++) {
            double x = edge.wave[start + i];
            dot += x * pattern.wave[i];
            power += x * x;
        }
        if (power <= 0)
            continue;
        float score = static_cast<float>(dot / std::sqrt(power));
        if (score > best.score)
            best = {score, start};
    }
    return best;
}
inline void normalize(Wave &w) {
    double p = 0;
    for (float x : w)
        p += x * x;
    if (p > 0)
        for (float &x : w)
            x /= static_cast<float>(std::sqrt(p));
}
inline Pattern seed(const Edge &e) {
    Pattern p{};
    std::copy_n(e.wave.begin() + lag, length, p.wave.begin());
    normalize(p.wave);
    return p;
}
inline float median(std::vector<float> v) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
// Align examples against the most common shape, excluding outliers.
inline int learn(const std::vector<Edge> &examples, Pattern &result) {
    Pattern ref{};
    int best = 0;
    for (const auto &e : examples) {
        auto candidate = seed(e);
        int votes = 0;
        for (const auto &item : examples)
            if (match(item, candidate).score >= 0.78f)
                ++votes;
        if (votes > best) {
            best = votes;
            ref = candidate;
        }
    }
    result = {};
    std::vector<float> levels, shifts;
    for (const auto &e : examples) {
        auto m = match(e, ref);
        if (m.score < 0.78f)
            continue;
        Wave w{};
        std::copy_n(e.wave.begin() + m.offset, length, w.begin());
        normalize(w);
        for (int i = 0; i < length; i++)
            result.wave[i] += w[i];
        levels.push_back(std::abs(e.peak));
        shifts.push_back(e.shift);
    }
    normalize(result.wave);
    result.level = median(levels);
    result.shift = median(shifts);
    return static_cast<int>(levels.size());
}

struct Training {
    std::vector<Edge> presses, releases;
    Edge pending{};
    bool up;
    explicit Training(bool plus) : up(plus) {}
    void add(const Edge &edge) {
        if (presses.size() >= 64)
            return;
        float level = std::abs(edge.peak);
        if (level < (up ? 1400.f : 80.f) || (!up && level > 1400))
            return;
        int64_t dt = edge.time - pending.time;
        if (pending.time && dt <= 300 * ms) {
            if (dt < 60 * ms)
                return;
            float ratio = level / std::abs(pending.peak);
            if (ratio >= 0.25f && ratio <= 4.f) {
                presses.push_back(pending);
                releases.push_back(edge);
                pending = {};
                return;
            }
        }
        if (edge.peak < 0)
            pending = edge;
    }
};

inline float lowerVolumeStep(float level) {
    // Snap to Windows' displayed percentage to avoid cumulative float drift.
    return std::max(0.f, std::round(level * 100.f) - 2.f) / 100.f;
}

inline bool withinVolumeRange(int key, float level) {
    return key > 0 ? level < 1.f : level > 0.f;
}

// Schedule repeats in capture time so a stalled stream cannot generate steps.
struct Detector {
    float trigger() const { return FrontEnd::threshold; }
    int held{};
    int64_t since{}, nextRepeat{};
    // A missed release must not keep sending commands indefinitely.
    static constexpr int repeatLimit = 64;
    int remaining{};
    int repeat(int64_t now) {
        if (softHold && weakDown >= 0 && now - weakDown >= 500 * ms) {
            softHold = false;
            since = weakDown;
            weakDown = -1;
            if (now - since > 650 * ms)
                return 0;
            held = -1;
            nextRepeat = now + 150 * ms;
            remaining = repeatLimit - 1;
            return -1;
        }
        if (!held || !remaining || now < nextRepeat)
            return 0;
        if (now - since >= 12000 * ms) {
            remaining = 0;
            return 0;
        }
        --remaining;
        nextRepeat = now + 150 * ms;
        return held;
    }
    int64_t weakDown = -1, lastRelease = -1, plusReleased = -1;
    bool softHold = false;
    float weakLevel{};
    int classify(const Edge &edge, const Profile &profile) {
        bool up = std::abs(edge.peak) > std::sqrt(profile.up.level * profile.down.level);
        return classifyScores(edge, profile, match(edge, up ? profile.up : profile.down).score,
                              match(edge, up ? profile.upRelease : profile.downRelease).score);
    }
    int classifyScores(const Edge &edge, const Profile &profile, float on, float off) {
        const float amplitude = std::abs(edge.peak);
        // A plus release is loud. For minus, compare the shape below:
        // ordinary background peaks can be as loud as a minus release.
        if (held && edge.time - since >= 25 * ms && amplitude >= profile.up.level * 0.12f)
            remaining = 0;
        const bool up = amplitude > std::sqrt(profile.up.level * profile.down.level);
        const auto &press = up ? profile.up : profile.down;
        const auto &release = up ? profile.upRelease : profile.downRelease;
        // Quiet minus clicks can have a release below 35% of the reference.
        if (weakDown >= 0 && edge.time - weakDown > 300 * ms) {
            // A quiet hold may have no repeat. Accept exactly one confirmed
            // release, never infer a held key from an ambiguous pulse alone.
            if (!up && edge.time - weakDown <= 12000 * ms &&
                weakLevel >= 0.20f * press.level && weakLevel <= 1.2f * press.level &&
                (plusReleased < 0 || weakDown - plusReleased >= 400 * ms)) {
                if (amplitude < 0.11f * press.level)
                    return 0;
                if (edge.peak > 0 && off >= 0.65f && off > on + 0.30f &&
                    amplitude >= 0.5f * weakLevel && amplitude <= 2.f * weakLevel) {
                    weakDown = -1;
                    softHold = false;
                    lastRelease = edge.time;
                    held = remaining = 0;
                    return -1;
                }
            }
            if (!softHold || edge.time - weakDown > 650 * ms)
                weakDown = -1;
        }
        // A faint release can stop a repeat without qualifying as a new press.
        bool minusActive = (held == -1 && remaining) || weakDown >= 0;
        if (minusActive && up) {
            weakDown = -1;
            softHold = false;
            remaining = 0;
        }
        // A release-like edge too early or too faint for a valid click is
        // still evidence against a hold. Never turn it into a volume step.
        if (!up && minusActive && edge.peak > 0 && off >= 0.60f && off > on + 0.25f &&
            (amplitude < 0.18f * press.level ||
             edge.time - (weakDown >= 0 ? weakDown : since) < 60 * ms)) {
            weakDown = -1;
            softHold = false;
            remaining = 0;
            held = 0;
            lastRelease = edge.time;
            return 0;
        }
        if (amplitude < (up ? 0.35f : 0.11f) * press.level || amplitude > 3.f * press.level)
            return 0;
        const auto elapsed = edge.time - since;
        if (held && elapsed < 25 * ms)
            return 0;
        const int key = up ? 1 : -1;
        // A second, much weaker press-shaped edge makes a continuous hold
        // ambiguous. Keep the original click eligible for release confirmation.
        if (!up && softHold && weakDown >= 0 && edge.time - weakDown >= 40 * ms &&
            amplitude < 0.5f * weakLevel && on >= 0.66f && on > off + 0.28f) {
            softHold = false;
            return 0;
        }
        if (held == -1 && !up && ((off >= 0.49f && off > on) ||
            (edge.peak > 0 && amplitude >= 0.55f * release.level)))
            remaining = 0;
        if (held && elapsed < 50 * ms)
            return 0;
        // A release before the repeat deadline must cancel the pending hold,
        // even if the click is too long to pass the short-click filter.
        if (!up && weakDown >= 0 && edge.time - weakDown >= 40 * ms &&
            off >= 0.45f && off > on) {
            auto duration = edge.time - weakDown;
            bool click = duration >= 60 * ms && duration <= 300 * ms &&
                off >= (softHold ? 0.47f : 0.62f) && off > on + 0.24f &&
                amplitude >= 0.18f * press.level && amplitude >= 0.28f * weakLevel && amplitude <= 3.f * weakLevel &&
                (edge.peak > 0 || edge.shift < 0);
            lastRelease = edge.time;
            weakDown = -1;
            softHold = false;
            held = 0;
            return click ? -1 : 0;
        }
        if (held == key && off >= 0.62f && off > on) {
            if (up) plusReleased = edge.time;
            remaining = 0;
            lastRelease = edge.time;
            held = 0;
            return 0;
        }
        if (edge.peak >= 0 || off >= on || (held == key && elapsed < 160 * ms))
            return 0;
        if (!up) {
            // Large transients following plus can resemble a minus press.
            // Keep short clicks available but require a clean match for a hold.
            bool afterPlus = plusReleased >= 0 && edge.time - plusReleased < 400 * ms;
            bool clickOnly = (afterPlus || amplitude > 1.2f * press.level) && on < 0.92f;
            bool uncertainShift = press.shift * release.shift < 0 &&
                edge.shift * press.shift < 0 && std::abs(edge.shift) > 0.25f * std::abs(release.shift);
            if (clickOnly || on < 0.85f || (on < 0.92f && uncertainShift) || amplitude < 0.35f * press.level) {
                // Normalize against the release score, not a narrow amplitude band.
                // The same remote produced peaks from 53 to 235 at different gains.
                bool distinct = on >= 0.66f && on > off + 0.28f &&
                                amplitude >= 0.17f * press.level;
                const bool pairOnly = on >= 0.58f && on > off + 0.40f &&
                                      amplitude >= 0.20f * press.level && !afterPlus && !remaining;
                if (pairOnly || distinct || (on >= 0.70f && on > off + 0.25f && amplitude >= 0.21f * press.level)) {
                    if (softHold && weakDown >= 0 && edge.time - weakDown < 500 * ms)
                        return 0;
                    // A release can ring like a weak minus 32-62 ms later.
                    // Still allow a quick click confirmed by its own release.
                    // Quiet presses can score below 0.78. Accept them only when
                    // the release template has little correlation in either polarity.
                    bool clearPress = on >= 0.78f ||
                        (on >= 0.72f && on - std::abs(off) >= 0.60f && amplitude >= 0.22f * press.level);
                    softHold = distinct && !clickOnly && clearPress && amplitude >= 0.20f * press.level &&
                               (lastRelease < 0 || edge.time - lastRelease >= 80 * ms);
                    remaining = 0;
                    weakDown = edge.time;
                    weakLevel = amplitude;
                }
                return 0;
            }
        } else if (on < 0.85f) {
            return 0;
        }
        weakDown = -1;
        softHold = false;
        held = key;
        since = edge.time;
        nextRepeat = since + 500 * ms;
        remaining = repeatLimit;
        return key;
    }
};
} // namespace pods
