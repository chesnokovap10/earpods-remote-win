#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <setupapi.h>
#include <shlwapi.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <devicetopology.h>
#include <winrt/base.h>
#include <atomic>
#include <thread>
#include "volume.h"
#include "tones.h"
#include <future>
#include "rtcodec.h"
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ksuser.lib")
#pragma comment(lib, "uuid.lib")

namespace pods {
using winrt::com_ptr;
using winrt::handle;
struct Devices {
    GUID category = KSCATEGORY_AUDIO;
    HDEVINFO set = SetupDiGetClassDevsW(&category, nullptr, nullptr, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    ~Devices() {
        if (set != INVALID_HANDLE_VALUE)
            SetupDiDestroyDeviceInfoList(set);
    }
    HANDLE wave(Codec codec) {
        SP_DEVICE_INTERFACE_DATA iface{};
        iface.cbSize = sizeof iface;
        for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &category, i, &iface); ++i) {
            DWORD size = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &size, nullptr);
            if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W))
                continue;
            std::vector<BYTE> bytes(size);
            auto info = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(bytes.data());
            info->cbSize = sizeof *info;
            if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, info, size, &size, nullptr))
                continue;
            auto path = info->DevicePath;
            if (!StrStrIW(path, hardware(codec).adapter) || !StrStrIW(path, L"rtmicinwave"))
                continue;
            HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE)
                return h;
        }
        return nullptr;
    }
};
com_ptr<IAudioEndpointVolume> externalMic(com_ptr<IMMDevice> &selected, Codec codec) {
    auto en = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
    com_ptr<IMMDeviceCollection> collection;
    winrt::check_hresult(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, collection.put()));
    UINT count = 0;
    collection->GetCount(&count);
    com_ptr<IAudioEndpointVolume> found;
    for (UINT i = 0; i < count; i++) {
        com_ptr<IMMDevice> dev;
        // A localized friendly name cannot identify the adapter or exclude the array.
        com_ptr<IDeviceTopology> topology;
        com_ptr<IConnector> connector;
        if (FAILED(collection->Item(i, dev.put())) ||
            FAILED(dev->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, topology.put_void())) ||
            FAILED(topology->GetConnector(0, connector.put())))
            continue;
        LPWSTR path = nullptr;
        if (FAILED(connector->GetDeviceIdConnectedTo(&path)) || !path)
            continue;
        const bool match = StrStrIW(path, hardware(codec).adapter) && StrStrIW(path, L"\\rtmicintopo");
        CoTaskMemFree(path);
        if (!match)
            continue;
        if (found)
            return {};
        selected = dev;
        winrt::check_hresult(
            dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, found.put_void()));
    }
    return found;
}

// Stop at either endpoint so later volume changes are not undone by a held key.
bool outputEndpoint(com_ptr<IAudioEndpointVolume> &volume, float &level) {
    com_ptr<IMMDeviceEnumerator> devices;
    com_ptr<IMMDevice> output;
    return SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(devices.put()))) &&
           SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, output.put())) &&
           SUCCEEDED(output->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                      volume.put_void())) &&
           SUCCEEDED(volume->GetMasterVolumeLevelScalar(&level));
}

// Inspect only sessions on the headset capture endpoint. A browser may
// keep an inactive session after recording ends. Ignore our own stream.
bool otherCapture(IAudioSessionManager2 *manager) {
    com_ptr<IAudioSessionEnumerator> sessions;
    winrt::check_hresult(manager->GetSessionEnumerator(sessions.put()));
    int count = 0;
    winrt::check_hresult(sessions->GetCount(&count));
    for (int i = 0; i < count; ++i) {
        com_ptr<IAudioSessionControl> control;
        winrt::check_hresult(sessions->GetSession(i, control.put()));
        AudioSessionState state{};
        winrt::check_hresult(control->GetState(&state));
        if (state != AudioSessionStateActive)
            continue;
        DWORD pid = 0;
        auto session = control.as<IAudioSessionControl2>();
        if (session->GetProcessId(&pid) != S_OK || pid != GetCurrentProcessId())
            return true;
    }
    return false;
}

struct VolumeInput {
    IAudioSessionManager2 *sessions = nullptr;
    bool interrupted = false;
    FrontEnd front;
    Detector detector;
    LimitFeedback limit;
    bool ready = false;
    struct PendingKey {
        com_ptr<IAudioEndpointVolume> endpoint;
        int key;
        bool repeat;
        float before, target;
        ULONGLONG deadline;
    } pending{};
    // At zero the endpoint itself is silent. Play the cue before the last
    // step and keep polling capture during the short lead time.
    std::future<bool> zeroCue;
    bool zeroPending{};
    float zeroFrom{};
    bool zeroRepeat{};
    ~VolumeInput() { report(false); }

    // SendInput is asynchronous. Let capture continue while the shell opens
    // the playback flyout, then correct from the pre-key level exactly once.
    void settle() {
        if (!pending.endpoint)
            return;
        auto &[endpoint, key, repeat, before, target, deadline] = pending;
        float current = 0;
        auto hr = endpoint->GetMasterVolumeLevelScalar(&current);
        if (SUCCEEDED(hr)) {
            auto result = keyResult(key, before, current, target, GetTickCount64() >= deadline);
            if (result == KeyResult::waiting)
                return;
            if (result == KeyResult::cancel || suspended || locked)
                hr = E_ABORT;
            else if (result == KeyResult::adjust)
                hr = endpoint->SetMasterVolumeLevelScalar(target, nullptr);
        }
        traceStep(key, repeat, before, target, hr);
        if (FAILED(hr)) {
            detector.remaining = 0;
        } else {
            if (!withinVolumeRange(key, target)) {
                if (limit.reached(key, target, buttonSounds, detector.remaining))
                    traceCue(int(Cue::high), playCue(Cue::high));
            } else if (buttonSounds) {
                traceCue(int(Cue::step), playCue(Cue::step));
            }
            if (before != target)
                report(true, key, repeat);
        }
        endpoint = nullptr;
    }
    void reset() {
        pending = {};
        zeroPending = false;
        front = {};
        detector = {};
        limit = {};
        if (ready)
            report(false);
        ready = false;
    }
    void step(int key, bool repeat, bool afterCue = false) {
        if (!key || suspended || locked || zeroPending)
            return;
        // Recheck before dispatch even between periodic session polls.
        if (sessions && (interrupted || otherCapture(sessions))) {
            interrupted = true;
            return;
        }
        com_ptr<IAudioEndpointVolume> endpoint;
        float level = 0;
        settle();
        if (pending.endpoint || !outputEndpoint(endpoint, level)) {
            detector.remaining = 0;
            return;
        }
        const float target = steppedVolume(level, key, stepPercent.load());
        if (limit.virtualStep(key, repeat) || !withinVolumeRange(key, level)) {
            if (limit.reached(key, level, buttonSounds, detector.remaining))
                traceCue(int(Cue::high), playCue(Cue::high));
            return;
        }
        if (afterCue && (level != zeroFrom || target != 0))
            return;
        if (needsLowCue(level, target, buttonSounds, afterCue)) {
            // Let the audio driver finish the boundary cue before silencing
            // the endpoint. Never raise the system volume to play a cue.
            zeroCue = std::async(std::launch::async, [] { return playCue(Cue::low, true); });
            zeroFrom = level;
            zeroRepeat = repeat;
            zeroPending = true;
            detector.remaining = 0;
            return;
        }
        INPUT keys[2]{};
        for (auto &input : keys) {
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = key > 0 ? VK_VOLUME_UP : VK_VOLUME_DOWN;
        }
        keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SetLastError(ERROR_SUCCESS);
        const auto sent = SendInput(2, keys, sizeof(INPUT));
        if (sent != 2) {
            auto error = GetLastError();
            if (sent == 1)
                SendInput(1, &keys[1], sizeof(INPUT));
            traceStep(key, repeat, level, target, HRESULT_FROM_WIN32(error ? error : ERROR_ACCESS_DENIED));
            detector.remaining = 0;
            return;
        }
        pending = {endpoint, key, repeat, level, target, GetTickCount64() + 100};
        settle();
    }
    void push(float sample, const Profile &profile) {
        front.push(sample, [&](const Edge &e) {
            if (e.time < ms * 500)
                return;
            const EdgeScores scores(e, profile);
            int key = detector.classifyScores(e, profile, scores.on, scores.off);
            step(key, false);
            traceEdge(e, profile, scores, detector.held, detector.weakDown >= 0, detector.remaining, key);
        }, detector.trigger());
    }
    void finish() {
        settle();
        if (zeroCue.valid() && zeroCue.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            traceCue(int(Cue::low), zeroCue.get());
            if (zeroPending) {
                zeroPending = false;
                step(-1, zeroRepeat, true);
            }
        }
        // Drain queued edges first. A pending peak may be the release.
        if (!front.peak)
            step(detector.repeat(front.clock), true);
        if (!ready && front.clock >= 500 * ms) {
            ready = true;
            report(true);
        }
    }
};

struct WavePin {
    explicit WavePin(Codec codec) : filter(Devices{}.wave(codec)) {}
    handle filter, pin, event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    KSRTAUDIO_BUFFER buffer{};
    unsigned last{};
    ULONGLONG previous{};
    bool io(void *req, DWORD len, void *out, DWORD size) {
        OVERLAPPED o{};
        o.hEvent = event.get();
        DWORD got = 0;
        if (!event)
            return false;
        ResetEvent(o.hEvent);
        if (DeviceIoControl(pin.get(), IOCTL_KS_PROPERTY, req, len, out, size, &got, &o))
            return true;
        if (GetLastError() != ERROR_IO_PENDING)
            return false;
        if (WaitForSingleObject(o.hEvent, 500) != WAIT_OBJECT_0)
            CancelIoEx(pin.get(), &o);
        return GetOverlappedResult(pin.get(), &o, &got, TRUE) != FALSE;
    }
    bool state(KSSTATE s) {
        KSPROPERTY k{KSPROPSETID_Connection, KSPROPERTY_CONNECTION_STATE, KSPROPERTY_TYPE_SET};
        return io(&k, sizeof k, &s, sizeof s);
    }
    ~WavePin() {
        if (pin) {
            state(KSSTATE_PAUSE);
            state(KSSTATE_STOP);
        }
    }
    bool exclusive(DWORD expected) {
        KSP_PIN prop{};
        prop.Property = {KSPROPSETID_Pin, KSPROPERTY_PIN_GLOBALCINSTANCES, KSPROPERTY_TYPE_GET};
        KSPIN_CINSTANCES counts{};
        DWORD bytes = 0;
        return DeviceIoControl(filter.get(), IOCTL_KS_PROPERTY, &prop, sizeof prop, &counts, sizeof counts,
                               &bytes, nullptr) &&
               bytes == sizeof counts && counts.PossibleCount == 1 && counts.CurrentCount == expected;
    }
    bool open() {
        if (!filter || !exclusive(0))
            return false;
        struct Request {
            KSPIN_CONNECT con;
            KSDATAFORMAT_WAVEFORMATEX fmt;
        } q{};
        q.con.Interface = {KSINTERFACESETID_Standard, KSINTERFACE_STANDARD_LOOPED_STREAMING, 0};
        q.con.Medium = {KSMEDIUMSETID_Standard, KSMEDIUM_STANDARD_DEVIO, 0};
        q.con.Priority = {KSPRIORITY_NORMAL, 1};
        auto &df = q.fmt.DataFormat;
        df.FormatSize = sizeof(q.fmt);
        df.SampleSize = 4;
        df.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
        df.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
        df.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
        q.fmt.WaveFormatEx = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
        HANDLE h = nullptr;
        if (KsCreatePin(filter.get(), &q.con, GENERIC_READ, &h))
            return false;
        pin.attach(h);
        if (!exclusive(1))
            return false;
        KSRTAUDIO_BUFFER_PROPERTY req{
            {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER, KSPROPERTY_TYPE_GET}, nullptr, 19200};
        if (!io(&req, sizeof req, &buffer, sizeof buffer) || !buffer.BufferAddress ||
            buffer.ActualBufferSize < 3840 || buffer.ActualBufferSize % 4)
            return false;
        previous = GetTickCount64();
        return state(KSSTATE_ACQUIRE) && state(KSSTATE_PAUSE) && state(KSSTATE_RUN);
    }
    bool poll(VolumeInput &input, const Profile &profile) {
        KSPROPERTY pos{KSPROPSETID_Audio, KSPROPERTY_AUDIO_POSITION, KSPROPERTY_TYPE_GET};
        KSAUDIO_POSITION cur{};
        if (!io(&pos, sizeof pos, &cur, sizeof cur))
            return false;
        auto now = GetTickCount64();
        auto size = buffer.ActualBufferSize;
        unsigned end = (cur.PlayOffset % size) & ~3u;
        if ((now - previous) * 192 >= size) {
            input.reset();
            last = end;
        }
        previous = now;
        MemoryBarrier();
        auto samples = static_cast<volatile short *>(buffer.BufferAddress);
        while (last != end) {
            input.push(samples[last / 2], profile);
            last = (last + 4) % size;
        }
        input.finish();
        return true;
    }
};
} // namespace pods
namespace pods {
struct Amp : RtCodec {
    IAudioEndpointVolume* input;
    explicit Amp(IAudioEndpointVolume* endpoint) : input(endpoint) {}
    bool changed = false;
    unsigned original[2]{};
    MicRoute selected{};
    bool init(Codec type) {
        auto spec = hardware(type);
        if (!spec.vendor || !connect(spec.vendor, spec.subsystem)) return false;
        original[0] = canUseAdc(*this,8);
        if (type==Codec::acer255) original[1] = canUseAdc(*this,9);
        return original[0] || original[1];
    }
    bool select(Codec type) {
        for (unsigned i=0;i<2;++i) {
            if (!original[i]) continue;
            auto candidate = activeMicRoute(*this,8+i);
            if (!candidate.adc) continue;
            if (selected.adc) return false;
            selected = candidate;
        }
        if (type==Codec::alc294) return selected==MicRoute{8,0x23,0x19};
        return selected.adc!=0;
    }
    bool route() const { return selected.adc && activeMicRoute(*this,selected.adc)==selected; }
    bool both(DWORD value) const {
        return get(selected.adc,11,0x2000)==value && get(selected.adc,11)==value;
    }
    bool enable() {
        if (!route() || !mutedAmp(*this,selected.adc))
            return false;
        changed = true;
        get(selected.adc, 3, 0x7025);
        return both(0x25);
    }
    ~Amp() {
        if (!changed)
            return;
        for (int i = 0; i < 5; i++) {
            // The driver owns the live input after unmute. Never mute it again.
            BOOL muted = FALSE;
            if (SUCCEEDED(input->GetMute(&muted)) && !muted)
                return;
            try {
                const auto saved = original[selected.adc-8];
                if (!both(saved))
                    get(selected.adc, 3, 0x7000 | saved);
                if (both(saved))
                    return;
            } catch (...) {
            }
            Sleep(10);
        }
        status = Status::restoreFailed;
    }
};

bool foregroundSession() {
    DWORD session = 0;
    return !suspended && !locked && ProcessIdToSessionId(GetCurrentProcessId(), &session) &&
           session == WTSGetActiveConsoleSessionId();
}

bool isMuted(IAudioEndpointVolume *volume) {
    BOOL value = FALSE;
    winrt::check_hresult(volume->GetMute(&value));
    return value != FALSE;
}

void listenShared(std::stop_token stop, const Profile &profile, IMMDevice *dev,
                  IAudioEndpointVolume *volume, IAudioSessionManager2 *sessions) {
    com_ptr<IAudioClient> client;
    auto open = [&](bool raw) -> HRESULT {
        client = nullptr;
        winrt::check_hresult(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.put_void()));
        if (raw) {
            auto advanced = client.try_as<IAudioClient2>();
            AudioClientProperties props{sizeof(props), FALSE, AudioCategory_Other, AUDCLNT_STREAMOPTIONS_RAW};
            if (!advanced || FAILED(advanced->SetClientProperties(&props)))
                return E_NOTIMPL;
        }
        WAVEFORMATEX format{WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
        return client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            0, 0, &format, nullptr);
    };
    // Request unprocessed samples only for our session. Leave recorders alone.
    bool raw = SUCCEEDED(open(true));
    if (!raw)
        winrt::check_hresult(open(false));
    traceShared(raw);
    const float scale = raw ? sharedRawScale : 1.f;
    com_ptr<IAudioCaptureClient> capture;
    winrt::check_hresult(client->GetService(__uuidof(IAudioCaptureClient), capture.put_void()));
    winrt::check_hresult(client->Start());
    VolumeInput input;
    input.sessions = sessions;
    status = Status::shared;
    ULONGLONG nextCheck = 0;
    while (!stop.stop_requested() && foregroundSession() && !isMuted(volume)) {
        auto now = GetTickCount64();
        if (input.interrupted || (now >= nextCheck && otherCapture(sessions))) {
            status = Status::recording;
            break;
        }
        if (now >= nextCheck)
            nextCheck = now + 100;
        UINT32 frames = 0;
        winrt::check_hresult(capture->GetNextPacketSize(&frames));
        while (frames && !stop.stop_requested() && !suspended && !locked) {
            BYTE *data = nullptr;
            DWORD flags = 0;
            winrt::check_hresult(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr));
            if (!frames)
                break;
            if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)
                input.reset();
            auto pcm = reinterpret_cast<const short *>(data);
            for (UINT32 i = 0; i < frames; ++i)
                input.push((flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.f : pcm[2 * i] * scale, profile);
            winrt::check_hresult(capture->ReleaseBuffer(frames));
            winrt::check_hresult(capture->GetNextPacketSize(&frames));
        }
        if (input.interrupted) {
            status = Status::recording;
            break;
        }
        input.finish();
        Sleep(5);
    }
    client->Stop();
}

void listen(std::stop_token stop, const Profile &profile, Codec codec) {
    com_ptr<IMMDevice> dev;
    auto volume = externalMic(dev, codec);
    if (!volume || !foregroundSession()) {
        status = Status::waiting;
        return;
    }
    auto muted = [&] { return isMuted(volume.get()); };
    // Release WASAPI before attempting to open a muted hardware stream.
    com_ptr<IAudioSessionManager2> sessions;
    auto recording = [&] {
        if (!sessions)
            winrt::check_hresult(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                              sessions.put_void()));
        return otherCapture(sessions.get());
    };
    while (!stop.stop_requested() && foregroundSession()) {
        const auto mode = selectMode(muted, recording);
        if (mode == Status::active)
            break;
        if (mode == Status::recording) {
            if (status.exchange(mode) != mode)
                report(false);
            Sleep(100);
            continue;
        }
        listenShared(stop, profile, dev.get(), volume.get(), sessions.get());
    }
    if (stop.stop_requested() || !foregroundSession())
        return;
    status = Status::waiting;
    WavePin stream(codec);
    // Destruction order matters: release the amp override before the pin.
    Amp amp(volume.get());
    if (!amp.init(codec) || !muted() || !stream.open())
        return;
    for (int i = 0; i < 12; ++i) {
        Sleep(5);
        if (stop.stop_requested() || !muted())
            return;
    }
    if (!stream.exclusive(1) || !amp.select(codec) || !muted() || !amp.enable())
        return;
    VolumeInput input;
    status = Status::active;
    auto nextCheck = GetTickCount64();
    while (!stop.stop_requested() && !suspended && !locked) {
        // Unmuting may also change the route. Skip the retry delay in that case.
        if (!muted()) {
            status = Status::unmuted;
            return;
        }
        auto now = GetTickCount64();
        if (now >= nextCheck) {
            DWORD active = 0;
            if (FAILED(dev->GetState(&active)) || active != DEVICE_STATE_ACTIVE || !foregroundSession() ||
                !stream.exclusive(1) || !amp.route())
                break;
            if (!amp.both(0x25))
                break;
            nextCheck = now + 250;
        }
        if (!stream.poll(input, profile))
            break;
        Sleep(5);
    }
    status = Status::waiting;
}
void run(std::stop_token stop, Profile profile, Codec codec) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        status = Status::error;
        return;
    }
    while (!stop.stop_requested()) {
        status = Status::waiting;
        try {
            listen(stop, profile, codec);
        } catch (...) {
            if (status != Status::restoreFailed)
                status = Status::error;
        }
        if (status == Status::restoreFailed)
            break;
        if (status == Status::unmuted && !suspended && !locked)
            continue;
        for (int i = 0; i < 20 && !stop.stop_requested(); i++)
            Sleep(100);
    }
    CoUninitialize();
}
} // namespace pods
