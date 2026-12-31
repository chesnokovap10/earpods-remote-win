#pragma once
#include "trace.h"
#include "profiles.h"
#define PODS_UI
#include "volume.h"
#include "tones.h"
#include "manager.h"
#include "playback.h"
#include <wtsapi32.h>

Handle shutdownEvent,showMenu;
std::atomic<bool> running=false;
std::jthread listenerThread,playerThread;

State snapshot(){
    std::lock_guard lock(gate);
    return state;
}
// Serialize menu edits and hold actions without holding the ETW event lock.
std::mutex settingsGate;
std::atomic<unsigned> settingsRevision{};
DWORD applySettings(Settings cfg){
    auto old=settings();
    if(cfg.volume && !old.volume){
        Codec codec;
        const auto version=driver(&codec);
        if(!knownDriver(codec,version)) return ERROR_NOT_SUPPORTED;
        pods::Profile profile{};
        if(!pods::load(profile,codec)) return ERROR_INVALID_DATA;
    }
    auto rc=saveSettings(cfg);
    if(!rc) ++settingsRevision;
    if(!rc && running){
        loggingEnabled=cfg.logging!=0;
        pods::stepPercent=cfg.volumeStep;
        pods::buttonSounds=cfg.buttonSounds!=0;
        if(cfg.volume!=old.volume) pods::configure(cfg.volume!=0);
        SetEvent(wake);
        if(cfg.v[7]!=old.v[7]) SetEvent(refresh);
        else if(!std::equal(std::begin(cfg.v),std::end(cfg.v),std::begin(old.v))){
            std::lock_guard lock(gate);
            cancelClicks();
            std::copy_n(cfg.v,7,button.cfg.v);
        }
    }
    return rc;
}
// Keep disk I/O and log rotation on the media thread.
std::string volumeLines;
void queueVolumeLog(){
    if(mediaLog.pending.empty()) return;
    std::lock_guard lock(gate);
    if(volumeLines.empty()) volumeLines.swap(mediaLog.pending);
    else if(volumeLines.size()<32768) volumeLines+=mediaLog.pending;
    mediaLog.pending.clear();
    SetEvent(wake);
}
void pods::traceEdge(const Edge &edge,const Profile &profile,EdgeScores scores,
                     int held,bool pending,int remaining,int key){
    if(!loggingEnabled) return;
    const auto amplitude=std::abs(edge.peak);
    const auto [plus,on,off]=scores;
    const auto& press=plus?profile.up:profile.down;
    const auto& release=plus?profile.upRelease:profile.downRelease;
    float core = status==Status::shared ? coreMatch(edge,plus || edge.peak<0 ? press : release) : 0;
    if(!key && amplitude<100 && std::max({on,off,core})<0.48f) return;
    mediaLog.line("volume candidate=%c peak=%.0f ratio=%.3f press=%.3f release=%.3f key=%d held=%d pending=%d left=%d core=%.3f mode=%s",
        plus?'+':'-',edge.peak,amplitude/press.level,on,off,key,held,
        pending,remaining,core,modeName(status.load()));
    queueVolumeLog();
}
void pods::traceCue(int cue,bool accepted){
    mediaLog.line("volume cue=%d accepted=%d",cue,accepted);
    queueVolumeLog();
}
void pods::traceShared(bool raw){
    mediaLog.line("volume shared raw=%d mode=unmute",raw);
    queueVolumeLog();
}
void pods::traceStep(int key,bool repeat,float before,float target,long result){
    mediaLog.line("volume step=%c repeat=%d before=%.2f target=%.2f HRESULT=%08lX mode=%s",
                  key>0?'+':'-',repeat,before,target,result,modeName(status.load()));
    queueVolumeLog();
}
void pods::report(bool ready,int key,bool repeat){
    if(!key){
        if (!ready && status == Status::recording)
            mediaLog.line("volume ready=0 mode=unmute-recording reason=other-capture");
        else if (!ready && status == Status::unmuted)
            mediaLog.line("volume ready=0 mode=unmute reason=mic-unmuted");
        else if (ready && status == Status::shared)
            mediaLog.line("volume ready=1 mode=unmute");
        else
            mediaLog.line("volume ready=%d mode=%s",ready,modeName(status.load()));
        queueVolumeLog();
    }
    std::lock_guard lock(gate);
    state.volumeReady=ready;
    state.volumeMode=static_cast<unsigned char>(status.load());
    if(key) history.volume(key,repeat,status==Status::shared);
    if(key>0) ++state.volumeUp;
    if(key<0) ++state.volumeDown;
    if(repeat) ++state.repeats;
    publish();
}
void mediaLoop(){
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    std::unique_ptr<MediaWatch> watch;
    TrackPanel panel;
    auto manager=openManager();
    FirstClick firstClick;
    uint64_t cursor=0;
    Entry events[64];
    State s{};
    for(;;){
        if(loggingEnabled && !watch){
            auto cfg=settings();
            logError=0;
            mediaLog.line("start commit=%s window=%d hold=%d debounce=%d flush=%d",buildCommit,cfg.v[4],cfg.v[5],cfg.v[6],cfg.v[7]);
            watch=std::make_unique<MediaWatch>(manager);
            mediaLog.flush();
        }else if(!loggingEnabled && watch){
            watch.reset();
            mediaLog.pending.clear();
        }
        HANDLE waits[]={quit,wake,watch?watch->sessions->h:nullptr,watch?watch->changed->h:nullptr};
        DWORD timeout=watch?watch->timeout():INFINITE;
        if(panel.manager) timeout=std::min<DWORD>(timeout,40);
        auto rc=WaitForMultipleObjects(waits[2] && waits[3]?4:2,waits,FALSE,timeout);
        uint64_t first=cursor;
        if(rc==WAIT_OBJECT_0 || rc==WAIT_OBJECT_0+1){
            std::lock_guard lock(gate);
            if(loggingEnabled && !volumeLines.empty()){
                if(mediaLog.pending.empty()) mediaLog.pending.swap(volumeLines);
                else mediaLog.pending+=volumeLines;
            }
            volumeLines.clear();
            if(rc==WAIT_OBJECT_0+1){
                s=state;
                first=copyPending(playbackRing,events,cursor,s.total);
            }
        }
        if(rc==WAIT_OBJECT_0) break;
        if(rc==WAIT_FAILED){auto err=GetLastError();mediaLog.line("wait error=%lu",err);break;}
        if(rc!=WAIT_OBJECT_0+1){
            if(rc==WAIT_TIMEOUT){
                if(panel.manager){
                    auto current=snapshot();
                    if(current.total!=cursor || pods::locked || pods::suspended ||
                       WTSGetActiveConsoleSessionId()!=current.session)
                        panel={};
                    else panel.poll();
                }
                if(watch && watch->timeout()==0) watch->delayed();
            }
            else watch->sample(rc==2?"sessions-changed":"playback-changed",rc==2);
            mediaLog.flush();
            continue;
        }
        if(first>cursor){
            firstClick.clear();
            mediaLog.line("overrun dropped=%llu",first-cursor);
        }
        cursor=first;
        while(cursor<s.total && WaitForSingleObject(quit,0)==WAIT_TIMEOUT){
            const auto& e=events[cursor++%64];
            if(e.kind==Down || e.kind==Reset || e.action) panel={};
            if(e.action) mediaLog.seq=cursor;
            auto age=GetTickCount64()-e.created;
            const auto& t=e.time;
            mediaLog.line("event=%llu at=%02u:%02u:%02u.%03u %s action=%s held=%dms ETW=%.3fms age=%llums lost=%lu",
                cursor,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,gestureName[e.kind],
                actionName[e.action],e.held,e.delay,age,s.lost);
            if(e.kind==Reset || e.kind==Single) firstClick.clear();
            if(e.kind==Reset || ((e.kind==Up || e.kind==Single) && !e.action)) continue;
            if(age>1000 || pods::locked || pods::suspended || WTSGetActiveConsoleSessionId()!=s.session){
                firstClick.clear();
                mediaLog.line("skipped=%s",age>1000?"stale":"inactive-session");
                continue;
            }
            auto plan=followUp(e.kind,e.action,firstClick.sent,bool(firstClick.target),firstClick.playing);
            if(plan==FollowUp::restore) firstClick.restore();
            if(e.kind==Down){
                if(pods::soundCenter(e.kind)){
                    const bool accepted=pods::playCue(pods::Cue::step);
                    mediaLog.line("center cue=step accepted=%d",accepted);
                }
                continue;
            }
            auto originalSource=firstClick.source;
            auto original=!firstClick.target ? MediaStatus::Closed :
                firstClick.playing ? MediaStatus::Playing : MediaStatus::Paused;
            if(e.kind==Up) firstClick.capture(manager);
            else firstClick.clear();
            if(plan==FollowUp::consumed) continue;
            if(!e.action) continue;
            if(e.action==toggleVolume){
                std::lock_guard lock(settingsGate);
                if(WaitForSingleObject(quit,0)!=WAIT_TIMEOUT || pods::locked || pods::suspended) continue;
                auto cfg=settings();
                cfg.volume=!cfg.volume;
                auto result=applySettings(cfg);
                if(!result && cfg.buttonSounds){
                    auto cue=cfg.volume?pods::Cue::enabled:pods::Cue::disabled;
                    mediaLog.line("volume cue=%d accepted=%d",int(cue),pods::playCue(cue));
                }
                mediaLog.line("volume toggle enabled=%d error=%lu",cfg.volume,result);
                continue;
            }
            auto error=sendMediaCommand(e.action,e.kind,original,originalSource,manager,panel);
            if(e.kind==Up) firstClick.sent=!error;
            if(error) panel={};
            if(watch) watch->arm();
            std::lock_guard lock(gate);
            state.mediaError=error;
            publish();
        }
        mediaLog.flush();
    }
    panel={};
    firstClick.clear();
    manager=nullptr;
    watch.reset();
    winrt::uninit_apartment();
    mediaLog.line("stop"); mediaLog.flush();
}
void startListening(){
    if(running) return;
    ResetEvent(quit); ResetEvent(wake); ResetEvent(refresh);
    clearClicks=false;
    const auto cfg=settings();
    loggingEnabled=cfg.logging!=0;
    {
        std::lock_guard lock(gate);
        button.reset(); state={}; history={};
        state.pid=GetCurrentProcessId();
        ProcessIdToSessionId(state.pid,&state.session);
        publish();
    }
    pods::stepPercent=cfg.volumeStep;
    pods::buttonSounds=cfg.buttonSounds!=0;
    pods::configure(cfg.volume!=0);
    running=true;
    playerThread=std::jthread(mediaLoop);
    listenerThread=std::jthread(listener);
}
void stopListening(){
    if(!running) return;
    SetEvent(quit);
    { std::lock_guard lock(settingsGate); pods::configure(false); }
    listenerThread.join();
    playerThread.join();
    running=false;
}
LRESULT CALLBACK notices(HWND hwnd,UINT msg,WPARAM event,LPARAM data){
    switch(msg){
    case WM_POWERBROADCAST:
        if(event==PBT_APMSUSPEND) pods::suspended=true;
        if(event==PBT_APMRESUMEAUTOMATIC || event==PBT_APMRESUMESUSPEND) pods::suspended=false;
        if(event==PBT_APMSUSPEND || event==PBT_APMRESUMEAUTOMATIC || event==PBT_APMRESUMESUSPEND)
            clearClicks=true;
        if(event==PBT_APMRESUMEAUTOMATIC || event==PBT_APMRESUMESUSPEND) SetEvent(refresh);
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        if(event==WTS_SESSION_LOCK || event==WTS_CONSOLE_DISCONNECT) pods::locked=true;
        if(event==WTS_SESSION_UNLOCK || event==WTS_CONSOLE_CONNECT) pods::locked=false;
        clearClicks=true; return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if(event) SetEvent(shutdownEvent); return 0;
    case WM_CLOSE: SetEvent(shutdownEvent); return 0;
    }
    return DefWindowProcW(hwnd,msg,event,data);
}
struct Endpoints final: IMMNotificationClient {
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
        if(id!=__uuidof(IUnknown) && id!=__uuidof(IMMNotificationClient)) return E_NOINTERFACE;
        *out=this; AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override {auto n=--refs; if(!n) delete this; return n;}
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR,DWORD) override {clearClicks=true;return S_OK;}
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {clearClicks=true;return S_OK;}
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {clearClicks=true;return S_OK;}
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow,ERole,LPCWSTR) override {return S_OK;}
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR,const PROPERTYKEY) override {return S_OK;}
};
