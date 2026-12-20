#pragma once
#include "trace.h"
#include "playback.h"
#include <wtsapi32.h>

Handle shutdownEvent,showMenu;
std::atomic<bool> running=false;
std::jthread listenerThread,playerThread;

State snapshot(){
    std::lock_guard lock(gate);
    return state;
}
void mediaLoop(){
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    std::unique_ptr<MediaWatch> watch;
    TrackPanel panel;
    uint64_t cursor=0;
    for(;;){
        if(loggingEnabled && !watch){
            auto cfg=settings();
            logError=0;
            mediaLog.line("start v0.3.7 window=%d hold=%d debounce=%d flush=%d",cfg.v[4],cfg.v[5],cfg.v[6],cfg.v[7]);
            watch=std::make_unique<MediaWatch>(openManager());
            mediaLog.flush();
        }else if(!loggingEnabled && watch){
            watch.reset();
            mediaLog.pending.clear();
        }
        HANDLE waits[]={quit,wake,watch?watch->sessions->h:nullptr,watch?watch->changed->h:nullptr};
        auto timeout=watch?watch->timeout():INFINITE;
        if(panel.manager) timeout=std::min<DWORD>(timeout,40);
        auto rc=WaitForMultipleObjects(waits[2] && waits[3]?4:2,waits,FALSE,timeout);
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
        auto s=snapshot();
        if(s.total-cursor>64){
            mediaLog.line("overrun dropped=%llu",s.total-cursor-64);
            cursor=s.total-64;
        }
        while(cursor<s.total && WaitForSingleObject(quit,0)==WAIT_TIMEOUT){
            const auto& e=s.ring[cursor++%64];
            if(e.kind==Down || e.kind==Reset || e.action) panel.manager=nullptr;
            if(e.action) mediaLog.seq=cursor;
            auto age=GetTickCount64()-e.created;
            const auto& t=e.time;
            mediaLog.line("event=%llu at=%02u:%02u:%02u.%03u %s action=%s held=%dms ETW=%.3fms age=%llums lost=%lu",
                cursor,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,gestureName[e.kind],
                actionName[e.action],e.held,e.delay,age,s.lost);
            if(!e.action || e.action>4) continue;
            if(age>1000 || WTSGetActiveConsoleSessionId()!=s.session){
                mediaLog.line("skipped=%s",age>1000?"stale":"inactive-session");
                continue;
            }
            auto error=sendMediaCommand(e.action,watch.get(),panel);
            if(watch) watch->arm();
            std::lock_guard lock(gate);
            state.mediaError=error;
            publish();
        }
        mediaLog.flush();
    }
    panel.manager=nullptr;
    watch.reset();
    winrt::uninit_apartment();
    mediaLog.line("stop"); mediaLog.flush();
}
void startListening(){
    if(running) return;
    ResetEvent(quit); ResetEvent(wake); ResetEvent(refresh);
    clearClicks=false;
    loggingEnabled=settings().logging!=0;
    {
        std::lock_guard lock(gate);
        button.reset(); state={};
        state.pid=GetCurrentProcessId();
        ProcessIdToSessionId(state.pid,&state.session);
        publish();
    }
    playerThread=std::jthread(mediaLoop);
    listenerThread=std::jthread(listener);
    running=true;
}
void stopListening(){
    if(!running) return;
    SetEvent(quit);
    listenerThread.join();
    playerThread.join();
    running=false;
}
LRESULT CALLBACK notices(HWND hwnd,UINT msg,WPARAM event,LPARAM data){
    switch(msg){
    case WM_POWERBROADCAST:
        if(event==PBT_APMSUSPEND || event==PBT_APMRESUMEAUTOMATIC || event==PBT_APMRESUMESUSPEND)
            clearClicks=true;
        if(event==PBT_APMRESUMEAUTOMATIC || event==PBT_APMRESUMESUSPEND) SetEvent(refresh);
        return TRUE;
    case WM_WTSSESSION_CHANGE: clearClicks=true; return 0;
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
