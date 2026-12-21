#pragma once
#include "common.h"
#include "acer.h"

constexpr GUID control={0x014d2cd1,0xecf3,0x4931,{0xa2,0x86,0x38,0x0b,0x0a,0x8e,0x01,0x8e}};
constexpr GUID msg82={0x615ee4d3,0xd448,0x320d,{0x5d,0x79,0x1e,0xca,0xea,0x37,0x7c,0xeb}};
constexpr GUID msg88={0xd60835c4,0x11d7,0x3c52,{0xba,0x27,0xc7,0x58,0x3c,0x5b,0x85,0x6e}};
Handle quit,refresh;
std::atomic<bool> clearClicks{};
std::mutex gate;
Shared* shared=nullptr;
Handle wake;
State state{};
Entry playbackRing[64]{};
// Caller holds gate. Copy only unread slots, keeping their original indices.
template<class T,size_t N>
uint64_t copyPending(const T (&ring)[N],T (&out)[N],uint64_t cursor,uint64_t total){
    if(cursor>total) cursor=0;
    if(total-cursor>N) cursor=total-N;
    for(auto i=cursor;i<total;++i) out[i%N]=ring[i%N];
    return cursor;
}
// Protected by gate. Volume steps must not enter the playback command queue.
struct MonitorEntry {
    Entry event{};
    int volume{};
    bool repeat{}, sharedInput{};
};
struct MonitorHistory {
    MonitorEntry ring[64]{};
    uint64_t total{};
    void volume(int key,bool repeat,bool sharedInput){
        auto& row=ring[total++%64];
        row={{},key,repeat,sharedInput};
        GetLocalTime(&row.event.time);
    }
} history;
Button button;
int64_t freq;
int64_t qpc(){ LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
int64_t micros(int64_t t){return t/freq*1000000+t%freq*1000000/freq;}

void publish(){
    if(!shared) return;
    InterlockedIncrement(&shared->revision);
    shared->data=state;
    InterlockedIncrement(&shared->revision);
}
void record(Kind k,int held,double delay=0){
    int action=(k>=Single && k<=Hold)?button.cfg.v[k-Single]:0;
    auto& e=playbackRing[state.total++%64];
    e={ {},k,action,held,delay,GetTickCount64() };
    GetLocalTime(&e.time);
    history.ring[history.total++%64]={e};
    if(k==Down) state.presses++;
    publish();
    if(wake) SetEvent(wake);
}
void cancelClicks(){
    button.reset();
    record(Reset,0);
}
void WINAPI onEvent(PEVENT_RECORD ev){
    const auto& h=ev->EventHeader;
    if(ev->UserDataLength<8) return;
    unsigned w[2]; memcpy(w,ev->UserData,sizeof w);
    if(w[0]!=32) return;
    if(w[1]==0x0400000d || w[1]==0x0400002d){
        std::lock_guard lock(gate);
        ++state.candidates;
        state.lastId=h.EventDescriptor.Id;
        state.lastProvider=h.ProviderId;
        state.lastValue=w[1];
        publish();
    }
    if(!((h.ProviderId==msg82 && h.EventDescriptor.Id==53) ||
         (h.ProviderId==msg88 && h.EventDescriptor.Id==54))) return;
    auto t=h.TimeStamp.QuadPart;
    auto lag=1000.*(qpc()-t)/freq;
    if((w[1]>>26)==3){
        std::lock_guard lock(gate);
        cancelClicks();
        return;
    }
    if(w[1]!=0x0400000d && w[1]!=0x0400002d) return;
    std::lock_guard lock(gate);
    if(clearClicks.exchange(false) || lag>1000){ cancelClicks(); return; }
    button.input(micros(t),w[1]==0x0400000d,[&](Kind k,int ms){record(k,ms,lag);});
}
struct Props {
    EVENT_TRACE_PROPERTIES p{};
    wchar_t name[128]{};
    Props(){
        p.Wnode.BufferSize=sizeof(*this);
        p.Wnode.Flags=WNODE_FLAG_TRACED_GUID;
        p.Wnode.ClientContext=1;
        p.LoggerNameOffset=sizeof(p);
        p.BufferSize=4; p.FlushTimer=1;
        p.LogFileMode=EVENT_TRACE_REAL_TIME_MODE|EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING;
    }
};
DWORD trace(int interval){
    wchar_t name[96];
    swprintf_s(name,L"EarPodsRemote-%lu-%llu",GetCurrentProcessId(),GetTickCount64());
    TRACEHANDLE session{};
    Props props;
    ULONG err=StartTraceW(&session,name,&props.p);
    if(err) return err;
    EVENT_TRACE_LOGFILEW log{};
    log.LoggerName=name;
    log.ProcessTraceMode=PROCESS_TRACE_MODE_REAL_TIME|PROCESS_TRACE_MODE_EVENT_RECORD|PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    log.EventRecordCallback=onEvent;
    TRACEHANDLE reader=OpenTraceW(&log);
    if(reader==INVALID_PROCESSTRACE_HANDLE) err=GetLastError();
    else err=EnableTraceEx2(session,&control,EVENT_CONTROL_CODE_ENABLE_PROVIDER,4,0x20,0,0,nullptr);
    Handle timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if(!timer) timer.reset(CreateWaitableTimerW(nullptr,FALSE,nullptr));
    Handle ended=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!timer || !ended) err=ERROR_NO_SYSTEM_RESOURCES;
    std::jthread consumer;
    if(!err){
        consumer=std::jthread([&]{ProcessTrace(&reader,1,nullptr,nullptr); SetEvent(ended);});
        {
            std::lock_guard lock(gate);
            state.active=true; state.error=0; publish();
        }
        HANDLE waits[]={quit,refresh,ended,timer};
        ULONG lost=0;
        for(;;){
            LARGE_INTEGER due; due.QuadPart=-10000LL*interval;
            if(!SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)){err=GetLastError(); break;}
            DWORD rc=WaitForMultipleObjects(4,waits,FALSE,INFINITE);
            if(rc<=1) break;
            if(rc!=3){err=ERROR_OPERATION_ABORTED; break;}
            Props out;
            err=ControlTraceW(session,name,&out.p,EVENT_TRACE_CONTROL_FLUSH);
            if(err) break;
            std::lock_guard lock(gate);
            auto losses=out.p.EventsLost+out.p.RealTimeBuffersLost;
            if(losses!=lost || clearClicks.exchange(false)){
                state.lost+=losses-lost;
                lost=losses;
                cancelClicks();
            }
            // Allow time for callbacks from the just-flushed buffer.
            button.advance(micros(qpc())-(interval+5)*1000LL,[](Kind k,int ms){record(k,ms);});
        }
    }
    auto stop=ControlTraceW(session,name,&props.p,EVENT_TRACE_CONTROL_STOP);
    if(stop && reader!=INVALID_PROCESSTRACE_HANDLE) CloseTrace(reader);
    if(consumer.joinable()) consumer.join();
    if(!stop && reader!=INVALID_PROCESSTRACE_HANDLE) CloseTrace(reader);
    return err?err:stop;
}
DWORD listenAcer(){
    auto hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(FAILED(hr)) return hr;
    struct Apartment { ~Apartment(){CoUninitialize();} } apartment;
    try{
        pods::RtCodec hw;
        if(!hw.connect(0x10ec0255,0x10251434)) return ERROR_NOT_SUPPORTED;
        AcerButton input;
        HANDLE events[]={quit,refresh};
        for(;;){
            bool connected=(hw.get(0x21,0xf09)&0x80000000)!=0;
            DWORD value=connected?readHeadset(hw):0;
            auto now=micros(qpc());
            {
                std::lock_guard lock(gate);
                if(clearClicks.exchange(false)){
                    input={};
                    cancelClicks();
                }
                auto edge=input.sample(connected,value,now);
                if(edge==AcerButton::cancel) cancelClicks();
                if(edge==AcerButton::press || edge==AcerButton::release)
                    button.input(now,edge==AcerButton::press,[](Kind k,int ms){record(k,ms);});
                button.advance(now,[](Kind k,int ms){record(k,ms);});
                if(state.active!=input.ready || state.error){
                    state.active=input.ready;
                    state.error=0;
                    publish();
                }
            }
            auto rc=WaitForMultipleObjects(2,events,FALSE,connected?button.cfg.v[7]:250);
            if(rc!=WAIT_TIMEOUT) return rc==WAIT_FAILED?GetLastError():0;
        }
    }catch(const winrt::hresult_error& e){return DWORD(e.code().value);}
}
void listener(){
    LARGE_INTEGER rate; QueryPerformanceFrequency(&rate); freq=rate.QuadPart;
    while(WaitForSingleObject(quit,0)==WAIT_TIMEOUT){
        ResetEvent(refresh);
        {
            std::lock_guard lock(gate);
            button.cfg=settings();
        }
        Codec codec;
        auto version=driver(&codec);
        auto err=codec==Codec::acer255
            ? (knownDriver(codec,version)?listenAcer():DWORD(ERROR_NOT_SUPPORTED))
            : trace(button.cfg.v[7]);
        {
            std::lock_guard lock(gate);
            state.active=false; state.error=err;
            cancelClicks();
        }
        if(err) WaitForSingleObject(quit,3000);
    }
}
