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
#include <functiondiscoverykeys_devpkey.h>
#include <winrt/base.h>
#include <atomic>
#include <thread>
#include "volume.h"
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
    HANDLE wave() {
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
            if (!StrStrIW(path, L"ven_10ec&dev_0294&subsys_104318d3") || !StrStrIW(path, L"rtmicinwave"))
                continue;
            HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE)
                return h;
        }
        return nullptr;
    }
};
com_ptr<IAudioEndpointVolume> externalMic(com_ptr<IMMDevice> &selected) {
    auto en = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
    com_ptr<IMMDeviceCollection> collection;
    winrt::check_hresult(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, collection.put()));
    UINT count = 0;
    collection->GetCount(&count);
    com_ptr<IAudioEndpointVolume> found;
    for (UINT i = 0; i < count; i++) {
        com_ptr<IMMDevice> dev;
        com_ptr<IPropertyStore> props;
        if (FAILED(collection->Item(i, dev.put())) || FAILED(dev->OpenPropertyStore(STGM_READ, props.put())))
            continue;
        PROPVARIANT name{};
        props->GetValue(PKEY_Device_FriendlyName, &name);
        bool match = name.vt == VT_LPWSTR && StrStrIW(name.pwszVal, L"Realtek") &&
                     (StrStrIW(name.pwszVal, L"Микрофон (") || StrStrIW(name.pwszVal, L"Microphone ("));
        PropVariantClear(&name);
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
bool repeatEndpoint(int key, com_ptr<IAudioEndpointVolume> &volume, float &level) {
    com_ptr<IMMDeviceEnumerator> devices;
    com_ptr<IMMDevice> output;
    return SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(devices.put()))) &&
           SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, output.put())) &&
           SUCCEEDED(output->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                      volume.put_void())) &&
           SUCCEEDED(volume->GetMasterVolumeLevelScalar(&level)) && withinVolumeRange(key, level);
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

template<class Decoder> struct VolumeInput {
    IAudioSessionManager2 *sessions = nullptr;
    bool interrupted = false;
    FrontEnd front;
    Decoder detector;
    bool ready = false;
    ~VolumeInput() { report(false); }
    void reset() {
        front = {};
        detector = {};
        if (ready)
            report(false);
        ready = false;
    }
    void step(int key, bool repeat) {
        if (!key || suspended || locked)
            return;
        // Recheck before dispatch even between periodic session polls.
        if (sessions && (interrupted || otherCapture(sessions))) {
            interrupted = true;
            return;
        }
        if (repeat) {
            com_ptr<IAudioEndpointVolume> endpoint;
            float level = 0;
            if (!repeatEndpoint(key, endpoint, level)) {
                detector.remaining = 0;
                return;
            }
            // Windows accelerates repeated volume-down keys. Keep the
            // initial key for the flyout, then apply fixed steps directly.
            if (key < 0 && detector.remaining < Decoder::repeatLimit - 1) {
                float target = lowerVolumeStep(level);
                auto hr = endpoint->SetMasterVolumeLevelScalar(target, nullptr);
                traceLower(level, target, hr);
                if (SUCCEEDED(hr))
                    report(true, key, true);
                if (FAILED(hr) || target == 0)
                    detector.remaining = 0;
                return;
            }
        }
        INPUT keys[2]{};
        for (auto &k : keys) {
            k.type = INPUT_KEYBOARD;
            k.ki.wVk = key > 0 ? VK_VOLUME_UP : VK_VOLUME_DOWN;
        }
        keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SetLastError(ERROR_SUCCESS);
        auto sent = SendInput(2, keys, sizeof(INPUT));
        traceStep(key, repeat, sent, sent == 2 ? ERROR_SUCCESS : GetLastError());
        if (sent == 2)
            report(true, key, repeat);
        else
            detector.remaining = 0;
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
    handle filter{Devices{}.wave()}, pin, event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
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
    bool poll(VolumeInput<Detector> &input, const Profile &profile) {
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
// RtCOM64 interfaces on the ASUS 1043:18D3. Only ADC 08, both input channels.
struct Verbs : IDispatch {
    virtual HRESULT STDMETHODCALLTYPE GetCodecAddress(DWORD *, DWORD *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SendVerb(DWORD, DWORD, DWORD, DWORD, DWORD *) = 0;
};
struct Base : IDispatch {
    virtual HRESULT STDMETHODCALLTYPE unused() = 0;
    virtual HRESULT STDMETHODCALLTYPE Init(DWORD *) = 0;
};
struct Amp {
    IAudioEndpointVolume* input;
    explicit Amp(IAudioEndpointVolume* endpoint) : input(endpoint) {}
    com_ptr<Verbs> codec;
    bool changed = false;
    DWORD get(DWORD node, DWORD verb, DWORD arg = 0) const {
        DWORD out = 0;
        winrt::check_hresult(codec->SendVerb(0, node, verb, arg, &out));
        return out;
    }
    bool init() {
        GUID cls{}, iid{}, baseId{};
        CLSIDFromString(L"{C6606CA5-2108-4CAF-8E52-1953F2DBF716}", &cls);
        CLSIDFromString(L"{48A11455-E534-4E9D-9630-9C71BB97A58F}", &iid);
        CLSIDFromString(L"{CF743829-4C33-457D-82CB-A00DE3308CD5}", &baseId);
        com_ptr<Base> base;
        DWORD ok = 0;
        return SUCCEEDED(CoCreateInstance(cls, nullptr, CLSCTX_INPROC_SERVER, iid, codec.put_void())) &&
               SUCCEEDED(codec->QueryInterface(baseId, base.put_void())) && SUCCEEDED(base->Init(&ok)) &&
               ok == 1 && get(0, 0xf00) == 0x10ec0294 && get(1, 0xf20) == 0x104318d3;
    }
    bool route() const { return get(8, 0xf06) != 0 && get(8, 0xf02) == 0x23 && get(0x23, 0xf01) == 0; }
    bool both(DWORD value) const { return get(8, 11, 0x2000) == value && get(8, 11) == value; }
    bool enable() {
        if (!route() || !both(0x80))
            return false;
        changed = true;
        get(8, 3, 0x7025);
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
                if (!both(0x80))
                    get(8, 3, 0x7080);
                if (both(0x80))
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
    VolumeInput<SharedDetector> input;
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

void listen(std::stop_token stop, const Profile &profile) {
    com_ptr<IMMDevice> dev;
    auto volume = externalMic(dev);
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
    WavePin stream;
    // Destruction order matters: release the amp override before the pin.
    Amp amp(volume.get());
    if (!amp.init() || !amp.both(0x80) || !muted() || !stream.open())
        return;
    for (int i = 0; i < 12; ++i) {
        Sleep(5);
        if (stop.stop_requested() || !muted())
            return;
    }
    if (!stream.exclusive(1) || !amp.route() || !muted() || !amp.enable())
        return;
    VolumeInput<Detector> input;
    status = Status::active;
    auto nextCheck = GetTickCount64();
    while (!stop.stop_requested() && !suspended && !locked) {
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
        // Check before every batch, independently of the slower route check.
        if (!muted()) {
            status = Status::unmuted;
            return;
        }
        if (!stream.poll(input, profile))
            break;
        Sleep(5);
    }
    status = Status::waiting;
}
void run(std::stop_token stop, Profile profile) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        status = Status::error;
        return;
    }
    while (!stop.stop_requested()) {
        status = Status::error;
        try {
            listen(stop, profile);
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
