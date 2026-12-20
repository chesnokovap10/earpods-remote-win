#pragma once
#include "volume_detector.h"

namespace pods {
// On ALC294, shared RAW button peaks measured about four times the
// WaveRT profile level. Scale only the detector input, never the device.
constexpr float sharedRawScale = 0.25f;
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

// Shared WASAPI input while no other application records. Keep its
// thresholds and repeat state independent of the muted WaveRT detector.
struct SharedDetector {
    int held{}, remaining{};
    int64_t weakDown = -1, lastRelease = -1, plusReleased = -1;
    int64_t since{}, nextRepeat{};
    float weakLevel{};
    // Shared RAW is scaled before filtering. Keep quiet onsets visible
    // even when the head of the pulse is below the old 22-unit gate.
    float trigger() const { return weakDown >= 0 ? 10.f : 14.f; }
    int repeat(int64_t now) {
        if (weakDown >= 0 && now - weakDown > 3500 * ms)
            weakDown = -1;
        if (held != 1 || !remaining || now < nextRepeat)
            return 0;
        if (now - since >= 12000 * ms) {
            remaining = 0;
            return 0;
        }
        --remaining;
        nextRepeat = now + 150 * ms;
        return 1;
    }
    bool requireClearRelease = false;
    bool cleanPress = false;
    bool fullPress = false;
    // Shared capture also carries speech. A single transient, however
    // similar, cannot establish that the button is still physically held.
    int sharedMinus(const Edge &edge, const Profile &profile, float on, float off, float core) {
        const float level = profile.down.level;
        const auto dt = edge.time - weakDown;
        if (weakDown >= 0 && dt > 3500 * ms)
            weakDown = -1;
        const float amplitude = std::abs(edge.peak);
        if (weakDown >= 0) {
            // A clear release can be much quieter than its press. Match
            // the two full waveforms before applying the noise floor.
            const bool distinctRelease = edge.peak > 0 && off >= 0.68f && off > on + 0.45f;
            // Input gain can change during a hold. When both edges match
            // independently, bound the release by its own calibration.
            const bool calibrated = cleanPress && edge.peak > 0 &&
                off >= 0.60f && off > on + 0.45f && core >= 0.45f &&
                amplitude >= 0.4f * profile.downRelease.level &&
                amplitude <= 2.0f * profile.downRelease.level;
            // A short tap can match both full templates even when the
            // peak is displaced relative to the 2 ms release window.
            const bool fullTap = cleanPress && dt <= 300 * ms && off >= 0.75f &&
                amplitude >= 0.55f * weakLevel;
            const bool matched = (fullPress && distinctRelease && (core >= 0.35f || fullTap)) ||
                (cleanPress && off >= 0.46f && off > on + 0.28f && core >= 0.64f);
            const bool confirmed = dt >= 60 * ms && amplitude >= 0.40f * weakLevel &&
                (calibrated || (matched && edge.peak > 0 && amplitude <= 1.7f * weakLevel));
            if (amplitude < 0.5f * weakLevel && !confirmed)
                return 0;
            const bool quiet = weakLevel < 0.25f * level;
            // For short taps a clean core can compensate for a noisy tail,
            // or vice versa. A sustained press still needs a clear release.
            const bool release = quiet
                ? (off > on + 0.10f && ((off >= 0.45f && core >= 0.64f) ||
                   (dt <= 300 * ms && ((off >= 0.38f && core >= 0.68f) ||
                                       (off >= 0.55f && core >= 0.35f)))))
                : (off >= 0.46f && on <= off + 0.26f);
            // With low gain the release can ring past zero. Accept a
            // dominant release template in the short tap window only.
            const bool tap = quiet && dt >= 75 * ms && dt <= 180 * ms &&
                amplitude >= 0.55f * weakLevel && amplitude <= 2.3f * weakLevel &&
                off > on + 0.22f && (edge.peak > 0 ? (core >= 0.45f && off >= 0.34f)
                                                  : (off >= 0.55f && on < 0.20f));
            const bool pair = tap || (dt >= 60 * ms && edge.peak > 0 &&
                amplitude >= 0.55f * weakLevel && amplitude <= 1.7f * weakLevel &&
                release && (dt <= 300 * ms || off >= 0.55f));
            // An uncertain onset is useful only if the other edge is
            // independently convincing. Never promote it to a hold.
            const bool clearRelease = edge.peak > 0 && off >= 0.65f &&
                                      off > on + 0.30f && core >= 0.70f;
            if (confirmed || (pair && (!requireClearRelease || clearRelease))) {
                weakDown = -1;
                lastRelease = edge.time;
                return -1;
            }
            // A release may split into two peaks one audio packet apart.
            // Retain a possible first lobe until the second arrives.
            if (quiet && edge.peak > 0 && amplitude <= 1.7f * weakLevel &&
                core >= 0.75f && on > off && off >= 0.35f)
                return 0;
            if (quiet && dt < 300 * ms && edge.peak > 0 && core < 0.55f)
                return 0;
            weakDown = -1;
        }
        // A fixed minimum for both correlations discarded genuine quiet
        // presses after input gain changes. Let one compensate for the other
        // only when the release will be checked against both templates.
        const bool quiet = amplitude < 0.25f * level;
        const bool clearCore = core >= 0.90f && on >= 0.60f && on > off + 0.50f;
        const bool strong = clearCore || (on >= 0.63f && on > off + 0.45f && core >= 0.70f);
        const bool tentative = on >= 0.65f && on > off + 0.30f &&
                               core >= 0.50f && (on + core) * 0.5f >= 0.68f;
        // With a noisy tail coreMatch can be zero. Keep the candidate
        // pending only; it cannot emit a step without a distinct release.
        const bool fullMatch = on >= 0.75f && on > off + 0.5f;
        const bool press = quiet ? (strong || tentative || fullMatch) : (on >= 0.52f && on > off + 0.08f);
        // Below 10% of calibration require two convincing waveforms.
        const bool faint = amplitude < 0.10f * level;
        if (faint && !(fullMatch && core >= 0.70f))
            return 0;
        if (edge.peak < 0 && amplitude >= 0.06f * level && amplitude <= 1.5f * level && press &&
            (plusReleased < 0 || edge.time - plusReleased >= 400 * ms) &&
            (lastRelease < 0 || edge.time - lastRelease >= 60 * ms)) {
            requireClearRelease = faint || (quiet && !strong);
            fullPress = fullMatch && !faint;
            // A noisy tail can zero the 2 ms score even when the entire
            // 12 ms template matches. Still require a separate release.
            cleanPress = !faint && (clearCore || (fullPress && (core >= 0.75f || on >= 0.90f)));
            weakDown = edge.time;
            weakLevel = amplitude;
        }
        return 0;
    }
    int classify(const Edge &edge, const Profile &profile) {
        const bool up = std::abs(edge.peak) > std::sqrt(profile.up.level * profile.down.level);
        const float on = match(edge, up ? profile.up : profile.down).score;
        float off = match(edge, up ? profile.upRelease : profile.downRelease).score;
        float core = coreMatch(edge, up ? profile.up : (edge.peak < 0 ? profile.down : profile.downRelease));
        if (!up && edge.peak > 0 && weakDown >= 0 && core >= 0.88f)
            off = std::max(off, core);
        return classifyScores(edge, profile, on, off, core);
    }
    int classifyScores(const Edge &edge, const Profile &profile, float on, float off, float core = 0) {
        const float amplitude = std::abs(edge.peak);
        const auto elapsed = edge.time - since;
        if (held && elapsed >= 25 * ms && amplitude >= profile.up.level * 0.12f)
            remaining = 0;
        if (amplitude <= std::sqrt(profile.up.level * profile.down.level)) {
            if (held && remaining)
                return 0;
            return sharedMinus(edge, profile, on, off, core);
        }
        weakDown = -1;
        // A release can be quieter than the onset. Handle it before
        // applying the press gate so it cannot leave a stale held key.
        if (held && elapsed < 50 * ms)
            return 0;
        if (held && off >= 0.62f && off > on) {
            lastRelease = plusReleased = edge.time;
            held = remaining = 0;
            return 0;
        }
        if (held && elapsed < 160 * ms)
            return 0;
        // The channel split already separates large plus impulses from
        // minus. At low gain use shape and polarity, not a second level
        // cutoff. An inverted peak needs an independent short-window match.
        const bool quiet = amplitude < 0.30f * profile.up.level;
        if (quiet) {
            if (on < 0.80f || on - off < 0.50f || (edge.peak < 0 && off > 0.30f))
                return 0;
            if (edge.peak > 0 && (on < 0.85f || core < 0.80f))
                return 0;
        } else {
            const bool distinct = on - off >= 0.40f;
            if (on < 0.85f || off >= on || (!distinct && (edge.peak > 0 ||
                amplitude < 0.35f * profile.up.level || amplitude > 3.f * profile.up.level)))
                return 0;
        }
        held = 1;
        since = edge.time;
        nextRepeat = since + 500 * ms;
        remaining = 64;
        return 1;
    }
};
} // namespace pods
