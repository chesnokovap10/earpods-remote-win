#pragma once
#include "trace.h"
#define PODS_UI
#include "volume.h"
#include "playback.h"
#include "session_audio.h"
#include <wtsapi32.h>

Handle shutdownEvent,showMenu;
std::atomic<bool> running=false;
std::jthread listenerThread,playerThread;

State snapshot(){
    std::lock_guard lock(gate);
    return state;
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
void pods::traceShared(bool raw){
    mediaLog.line("volume shared raw=%d mode=unmute",raw);
    queueVolumeLog();
}
void pods::traceLower(float before,float target,long result){
    mediaLog.line("volume step=- repeat=1 before=%.2f target=%.2f HRESULT=%08lX mode=%s",before,target,result,modeName(status.load()));
    queueVolumeLog();
}
void pods::traceStep(int key,bool repeat,unsigned sent,unsigned long error){
    mediaLog.line("volume step=%c repeat=%d sent=%u/2 error=%lu mode=%s",key>0?'+':'-',repeat,sent,error,modeName(status.load()));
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
    SessionFade fade;
    uint64_t cursor=0;
    Entry events[64];
    State s{};
    for(;;){
        if(loggingEnabled && !watch){
            auto cfg=settings();
            logError=0;
            mediaLog.line("start commit=%s window=%d hold=%d debounce=%d flush=%d",buildCommit,cfg.v[4],cfg.v[5],cfg.v[6],cfg.v[7]);
            watch=std::make_unique<MediaWatch>(openManager());
            mediaLog.flush();
        }else if(!loggingEnabled && watch){
            watch.reset();
            mediaLog.pending.clear();
        }
        HANDLE waits[]={quit,wake,watch?watch->sessions->h:nullptr,watch?watch->changed->h:nullptr};
        fade.expire();
        auto timeout=std::min<DWORD>(fade.timeout(),watch?watch->timeout():INFINITE);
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
                    if(current.total!=cursor || WTSGetActiveConsoleSessionId()!=current.session)
                        panel.manager=nullptr;
                    else panel.poll();
                }
                if(watch && watch->timeout()==0) watch->delayed();
            }
            else watch->sample(rc==2?"sessions-changed":"playback-changed",rc==2);
            mediaLog.flush();
            continue;
        }
        if(first>cursor){
            mediaLog.line("overrun dropped=%llu",first-cursor);
            fade.release();
        }
        cursor=first;
        while(cursor<s.total && WaitForSingleObject(quit,0)==WAIT_TIMEOUT){
            const auto& e=events[cursor++%64];
            if(e.kind==Down || e.kind==Reset || e.action) panel.manager=nullptr;
            if(e.action) mediaLog.seq=cursor;
            auto age=GetTickCount64()-e.created;
            const auto& t=e.time;
            mediaLog.line("event=%llu at=%02u:%02u:%02u.%03u %s action=%s held=%dms ETW=%.3fms age=%llums lost=%lu",
                cursor,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,gestureName[e.kind],
                actionName[e.action],e.held,e.delay,age,s.lost);
            if(e.kind==Down){
                if(e.fastPause && age<100 && WTSGetActiveConsoleSessionId()==s.session){
                    try{
                        auto manager=watch && watch->manager ? watch->manager : openManager();
                        auto session=manager ? manager.GetCurrentSession() : MediaSession{nullptr};
                        if(session && session.GetPlaybackInfo().PlaybackStatus()==MediaStatus::Playing)
                            fade.begin(session.SourceAppUserModelId().c_str());
                    }catch(const winrt::hresult_error& ex){mediaException("fast-pause",ex);}
                }
                continue;
            }
            if(e.kind==Up) continue;
            if(!e.action || e.action>4){fade.release();continue;}
            if(age>1000 || WTSGetActiveConsoleSessionId()!=s.session){
                fade.release();
                mediaLog.line("skipped=%s",age>1000?"stale":"inactive-session");
                continue;
            }
            auto error=sendMediaCommand(e.action,watch.get(),panel);
            if(fade){
                // Keep buffered audio silent while the player handles the command.
                if(!error) WaitForSingleObject(quit,100);
                fade.release();
            }
            if(watch) watch->arm();
            std::lock_guard lock(gate);
            state.mediaError=error;
            publish();
        }
        mediaLog.flush();
    }
    fade.release();
    panel.manager=nullptr;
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
    playerThread=std::jthread(mediaLoop);
    listenerThread=std::jthread(listener);
    pods::configure(cfg.volume!=0);
    running=true;
}
void stopListening(){
    if(!running) return;
    SetEvent(quit);
    pods::configure(false);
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
