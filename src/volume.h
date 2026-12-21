#pragma once
#include "volume_detector.h"
#include "codec.h"
#include <atomic>
#include <thread>

namespace pods {
enum class Status { off, waiting, unmuted, recording, shared, active, noProfile, error, restoreFailed };
// Only the selected listener owns a decoder. Leaving its scope drops
// pending presses and scheduled repeats before the next listener starts.
template<class Muted, class Recording>
Status selectMode(Muted muted, Recording otherRecorder) {
    if (muted())
        return Status::active;
    if (otherRecorder())
        return Status::recording;
    return Status::shared;
}
inline const char *modeName(Status value) {
    switch (value) {
    case Status::active: return "mute";
    case Status::shared: return "unmute";
    case Status::recording: return "unmute-recording";
    default: return "inactive";
    }
}
inline std::atomic<Status> status{Status::off};
inline std::atomic<int> stepPercent{5};
inline std::jthread worker;
inline std::atomic<bool> suspended{}, locked{};
// Compute the same two template scores once for recognition and diagnostics.
struct EdgeScores {
    bool plus;
    float on, off;
    EdgeScores(const Edge &edge, const Profile &p)
        : plus(std::abs(edge.peak) > std::sqrt(p.up.level * p.down.level)),
          on(match(edge, plus ? p.up : p.down).score),
          off(match(edge, plus ? p.upRelease : p.downRelease).score) {}
};
void traceEdge(const Edge &edge, const Profile &profile, EdgeScores scores,
               int held, bool pending, int remaining, int key);
void traceShared(bool raw);
void traceCue(int cue, bool accepted);
void traceStep(int key, bool repeat, float before, float target, long result);
void report(bool ready, int key = 0, bool repeat = false);
void run(std::stop_token stop, Profile profile, Codec codec);
#ifdef PODS_UI
inline bool load(Profile &p, Codec codec) {
    return loadProfile(folder(),codec,p);
}
inline void configure(bool enabled) {
    if (worker.joinable()) {
        worker.request_stop();
        worker.join();
    }
    if (status == Status::restoreFailed)
        return;
    status = Status::off;
    if (!enabled)
        return;
    Codec codec;
    const auto version=driver(&codec);
    if (!knownDriver(codec,version)) {
        status = Status::error;
        return;
    }
    Profile p{};
    if (!load(p,codec)) {
        status = Status::noProfile;
        return;
    }
    status = Status::waiting;
    worker = std::jthread(run, p, codec);
}
inline const wchar_t *description(Status value) {
    switch (value) {
    case Status::off:
        return L"Выкл";
    case Status::waiting:
        return L"Ожидание гарнитуры";
    case Status::unmuted:
        return L"Переход в общий режим";
    case Status::restoreFailed:
        return L"Ошибка возврата MUTE!";
    case Status::recording:
        return L"UNMUTE, микрофон занят другой программой, ± на паузе";
    case Status::shared:
        return L"UNMUTE, общий режим";
    case Status::active:
        return L"MUTE, монопольный режим";
    case Status::noProfile:
        return L"Нет корректного профиля громкости для кодека";
    default:
        return L"Вход Realtek недоступен";
    }
}
#endif
} // namespace pods
