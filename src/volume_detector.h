#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstdio>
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
// Appended in v2. Defaults reproduce the original v1 decision thresholds.
struct MinusCalibration {
    float immediateScore = .85f;
    float weakPairRelease = .62f;
    float ambiguousHoldRatio = .25f;
    float faintLateRatio = 0.f; // v3: require stronger confirmation for two faint edges
    bool valid() const {
        return immediateScore >= .85f && immediateScore <= 1.f &&
               weakPairRelease >= .62f && weakPairRelease <= 1.f &&
               ambiguousHoldRatio >= .20f && ambiguousHoldRatio <= .35f &&
               faintLateRatio >= 0.f && faintLateRatio <= .35f;
    }
};
struct Profile {
    uint32_t version = 0x45505201;
    Pattern up, upRelease, down, downRelease;
    MinusCalibration minus{};
    bool valid() const {
        if ((version < 0x45505201 || version > 0x45505203) || !minus.valid() || !(up.level > down.level * 3))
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

inline bool readProfile(FILE *file, Profile &profile) {
    constexpr size_t originalSize = offsetof(Profile, minus);
    constexpr size_t v2Fields = offsetof(MinusCalibration, faintLateRatio);
    static_assert(originalSize == 9252 && originalSize + v2Fields == 9264 && sizeof(Profile) == 9268);
    Profile tmp{};
    if (fread(&tmp, originalSize, 1, file) != 1)
        return false;
    const size_t extra = tmp.version == 0x45505203 ? sizeof tmp.minus :
                         tmp.version == 0x45505202 ? v2Fields : 0;
    if (extra && fread(&tmp.minus, extra, 1, file) != 1)
        return false;
    if (fgetc(file) != EOF || ferror(file) || !tmp.valid())
        return false;
    profile = tmp;
    return true;
}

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

inline float steppedVolume(float level, int key, int percent) {
    // Snap to Windows' displayed percentage to avoid cumulative float drift.
    return std::clamp(std::round(level * 100.f) + key * percent, 0.f, 100.f) / 100.f;
}

inline bool withinVolumeRange(int key, float level) {
    return key > 0 ? level < 1.f : level > 0.f;
}

// At maximum keep the detector's original repeat schedule for tones only.
// A later external volume change must not turn these back into real steps.
struct LimitFeedback {
    bool atMax = false;
    bool reached(int key, float level, bool sounds, int& remaining) {
        atMax = key > 0 && level >= 1.f && sounds;
        if (!atMax) remaining = 0;
        return atMax;
    }
    bool virtualStep(int key, bool repeat) {
        if (!repeat || key < 0) atMax = false;
        return atMax;
    }
};

inline bool needsLowCue(float before, float target, bool sounds, bool alreadyPlayed) {
    return sounds && !alreadyPlayed && before > 0.f && target == 0.f;
}

// Only correct a system key after the output moved in its direction.
enum class KeyResult { waiting, complete, adjust, cancel };
inline KeyResult keyResult(int key, float before, float current, float target, bool expired) {
    if (current == target)
        return KeyResult::complete;
    if (expired || (current - before) * key < 0)
        return KeyResult::cancel;
    return current == before ? KeyResult::waiting : KeyResult::adjust;
}

// Keep RAW peaks (~5k to ~28k) within the calibrated plus range.
constexpr float sharedRawScale = 0.5f;

// Diagnostic only. The detector below uses full template scores.
// The shared microphone adds speech and baseline drift to the pulse.
// Compare the centred 2 ms core around the peak, allowing up to 6 samples
// of jitter. Require a transient, not a continuous tone.
inline float coreMatch(const Edge &e, const Pattern &pattern) {
    constexpr int n = 2 * ms;
    double tail = 0;
    for (int i = 4 * ms; i < 12 * ms; ++i) {
        double v = e.wave[i] - e.wave[i - 1];
        tail += v * v;
    }
    double sum = 0, power = 0;
    for (int i = 0; i < n; ++i) {
        double y = pattern.wave[i];
        sum += y;
        power += y * y;
    }
    power -= sum * sum / n;
    if (power <= 0)
        return 0;
    float best = 0;
    for (int start = lag - 6; start <= lag + 6; ++start) {
        double dot = 0, sx = 0, xx = 0, slope = 0;
        for (int i = 0; i < n; ++i) {
            double x = e.wave[start + i];
            double d = x - e.wave[start + i - 1];
            slope += d * d;
            sx += x;
            xx += x * x;
            dot += x * pattern.wave[i];
        }
        xx -= sx * sx / n;
        if (xx > 0 && slope > tail)
            best = std::max(best, static_cast<float>((dot - sx * sum / n) / std::sqrt(xx * power)));
    }
    return best;
}

// Schedule repeats in capture time so a stalled stream cannot generate steps.
struct Detector {
    float trigger() const { return 30.f; }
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
    unsigned weakNoise{};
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
        // A shared RAW release can exceed the 3x limit for new presses.
        // Cancel both pending and active repeats before filtering that edge.
        if (!up && amplitude > 3.f * press.level && (held == -1 || weakDown >= 0) &&
            (edge.peak > 0 || (off >= 0.49f && off > on))) {
            weakDown = -1;
            softHold = false;
            held = remaining = 0;
            lastRelease = edge.time;
            return 0;
        }
        // A second weak press after the click window makes a pending
        // quiet hold ambiguous. Cancel before the faint-edge early return.
        if (!up && softHold && weakDown >= 0 && edge.time - weakDown > 300 * ms &&
            edge.time - weakDown < 500 * ms && edge.peak < 0 &&
            amplitude >= 0.11f * press.level && amplitude < 0.65f * weakLevel &&
            on >= 0.60f && on > off + 0.28f) {
            softHold = false;
            weakDown = -1;
            return 0;
        }
        // Repeated press-like peaks make a late release less reliable.
        if (!up && weakDown >= 0 && !softHold && edge.peak < 0 &&
            amplitude >= .11f * press.level && on >= .50f && on > off + .28f)
            ++weakNoise;
        // Quiet minus clicks can have a release below 35% of the reference.
        if (weakDown >= 0 && edge.time - weakDown > 300 * ms) {
            // A quiet hold may have no repeat. Accept exactly one confirmed
            // release, never infer a held key from an ambiguous pulse alone.
            if (!up && edge.time - weakDown <= 12000 * ms &&
                weakLevel >= 0.20f * press.level && weakLevel <= 1.2f * press.level &&
                (plusReleased < 0 || weakDown - plusReleased >= 400 * ms)) {
                if (amplitude < 0.11f * press.level)
                    return 0;
                const bool faint = std::max(weakLevel, amplitude) < profile.minus.faintLateRatio * press.level;
                const float required = (faint || weakNoise >= 2) ?
                    std::max(.65f, profile.minus.weakPairRelease) : .65f;
                if (edge.peak > 0 && off >= required && off > on + 0.30f &&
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
            // A quiet release needs confirmation even after a louder onset.
            const bool quietRelease = amplitude < 0.35f * press.level;
            const bool faintPair = std::max(weakLevel, amplitude) < 0.25f * press.level;
            float required = softHold && !quietRelease ? 0.47f : 0.62f;
            if (faintPair || (!softHold && weakLevel < 0.55f * press.level && quietRelease))
                required = profile.minus.weakPairRelease;
            bool click = duration >= 60 * ms && duration <= 300 * ms &&
                off >= required && off > on + 0.24f &&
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
            const float immediate = amplitude < 0.55f * press.level ? profile.minus.immediateScore : 0.85f;
            if (clickOnly || on < immediate || (on < 0.92f && uncertainShift) || amplitude < 0.35f * press.level) {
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
                    const bool quiet = amplitude >= 0.22f * press.level && amplitude < 0.35f * press.level;
                    bool clearPress = on >= 0.78f ||
                        (quiet && on >= 0.72f && on - std::abs(off) >= 0.60f);
                    // Below the calibrated hold threshold, a positive match to
                    // both templates is ambiguous. Keep release confirmation
                    // available, but never start repeating on silence alone.
                    const bool quietAmbiguous = amplitude < profile.minus.ambiguousHoldRatio * press.level && off > 0.10f;
                    softHold = distinct && !clickOnly && clearPress && !quietAmbiguous &&
                               amplitude >= 0.20f * press.level &&
                               (lastRelease < 0 || edge.time - lastRelease >= 80 * ms);
                    remaining = 0;
                    weakDown = edge.time;
                    weakLevel = amplitude;
                    weakNoise = 0;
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
