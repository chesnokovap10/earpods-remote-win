#pragma once
#include "volume_detector.h"

namespace pods {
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

// Intentional copy of the MUTE detector. Tune WASAPI thresholds,
// release handling and repeats here independently of WaveRT.
// Schedule repeats in capture time so a stalled stream cannot generate steps.
struct SharedDetector {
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
