#pragma once
#include "volume_detector.h"
#include <atomic>
#include <thread>

namespace pods {
enum class Status { off, waiting, active, noProfile, error, restoreFailed };
inline std::atomic<Status> status{Status::off};
inline std::jthread worker;
inline std::atomic<bool> suspended{}, locked{};
void traceEdge(const Edge &edge, const Profile &profile, const Detector &detector, int key);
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
    case Status::restoreFailed:
        return L"Ошибка возврата MUTE!";
    case Status::active:
        return L"Вкл, микрофон открыт";
    case Status::noProfile:
        return L"Нет профиля volume.bin";
    default:
        return L"Вход Realtek недоступен";
    }
}
#endif
} // namespace pods
