#pragma once
#include "shared_detector.h"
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
void traceLower(float before, float target, long result);
void traceStep(int key, bool repeat, unsigned sent, unsigned long error);
void report(bool ready, int key = 0, bool repeat = false);
void run(std::stop_token stop, Profile profile);
#ifdef PODS_UI
inline bool load(Profile &p) {
    auto path = folder();
    if (path.empty())
        return false;
    FILE *f = nullptr;
    if (_wfopen_s(&f, (path + L"\\volume.bin").c_str(), L"rb"))
        return false;
    bool ok = fread(&p, sizeof p, 1, f) == 1 && fgetc(f) == EOF && p.valid();
    fclose(f);
    return ok;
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
    if (driver() != L"6.0.9888.1") {
        status = Status::error;
        return;
    }
    Profile p{};
    if (!load(p)) {
        status = Status::noProfile;
        return;
    }
    status = Status::waiting;
    worker = std::jthread(run, p);
}
inline const wchar_t *description() {
    switch (status.load()) {
    case Status::off:
        return L"Выкл";
    case Status::waiting:
        return L"Ожидание гарнитуры";
    case Status::unmuted:
        return L"Переход в общий режим";
    case Status::restoreFailed:
        return L"Ошибка возврата MUTE!";
    case Status::recording:
        return L"UNMUTE + запись, кнопки на паузе";
    case Status::shared:
        return L"UNMUTE, общий режим";
    case Status::active:
        return L"MUTE, монопольный режим";
    case Status::noProfile:
        return L"Нет профиля volume.bin";
    default:
        return L"Вход Realtek недоступен";
    }
}
#endif
} // namespace pods
