#pragma once
#include "media_log.h"
#include <audiopolicy.h>
#include <chrono>
#include <cmath>
#include <winrt/base.h>

wstring processName(DWORD pid){
    Handle proc=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    wchar_t file[2048];
    DWORD size=DWORD(std::size(file));
    if(!proc || !QueryFullProcessImageNameW(proc,0,file,&size)) return {};
    auto slash=wcsrchr(file,L'\\');
    return slash?slash+1:file;
}

// Enumerate playback sessions only. Do not access endpoint volume or capture devices.
winrt::com_ptr<ISimpleAudioVolume> findAudio(const wchar_t* name){
    winrt::com_ptr<IMMDeviceEnumerator> devices;
    winrt::com_ptr<IMMDevice> device;
    winrt::com_ptr<IAudioSessionManager2> manager;
    winrt::com_ptr<IAudioSessionEnumerator> list;
    int count=0;
    if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(devices.put()))) ||
       FAILED(devices->GetDefaultAudioEndpoint(eRender,eMultimedia,device.put())) ||
       FAILED(device->Activate(__uuidof(IAudioSessionManager2),CLSCTX_ALL,nullptr,manager.put_void())) ||
       FAILED(manager->GetSessionEnumerator(list.put())) || FAILED(list->GetCount(&count))) return {};
    winrt::com_ptr<ISimpleAudioVolume> result;
    for(int i=0;i<count;i++){
        winrt::com_ptr<IAudioSessionControl> base;
        if(FAILED(list->GetSession(i,base.put()))) continue;
        auto s=base.try_as<IAudioSessionControl2>();
        DWORD pid=0; AudioSessionState audioState{};
        if(!s || FAILED(s->GetState(&audioState)) || FAILED(s->GetProcessId(&pid)) || !pid) continue;
        auto exe=processName(pid);
        if(exe.empty() || _wcsicmp(exe.c_str(),name)!=0) continue;
        auto volume=s.try_as<ISimpleAudioVolume>();
        if(!volume) return {};
        if(audioState!=AudioSessionStateActive) continue;
        if(result) return {};
        result=volume;
    }
    return result;
}

// Attenuate only this session's channels. Leave mute and the mixer slider alone.
struct SessionFade {
    winrt::com_ptr<IChannelAudioVolume> owned;
    std::array<float,32> original{},last{};
    UINT count=0;
    ULONGLONG since=0;
    explicit operator bool() const { return bool(owned); }
    bool begin(const wchar_t* name){
        if(owned) return false;
        auto volume=findAudio(name);
        BOOL muted=TRUE;
        if(!volume || FAILED(volume->GetMute(&muted)) || muted){
            mediaLog.line("fade fallback: no unique unmuted session"); return false;
        }
        return acquire(volume.try_as<IChannelAudioVolume>());
    }
    bool acquire(winrt::com_ptr<IChannelAudioVolume> channels){
        if(owned || !channels || FAILED(channels->GetChannelCount(&count)) ||
           !count || count>original.size() || FAILED(channels->GetAllVolumes(count,original.data()))) return false;
        if(std::all_of(original.begin(),original.begin()+count,[](float x){return x==0;})) return false;
        owned=std::move(channels);
        since=GetTickCount64();
        last=original;
        auto hr=ramp(false);
        mediaLog.line("fade out channels=%u result=%08X",count,unsigned(hr));
        if(hr==S_OK) return true;
        if(hr==S_FALSE) owned=nullptr;
        else release();
        return false;
    }
    HRESULT ramp(bool up){
        // Raised cosine, paced by a high-resolution timer only during a gesture.
        Handle timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
        if(!timer) return HRESULT_FROM_WIN32(GetLastError());
        const auto start=std::chrono::steady_clock::now();
        const int steps=up?10:15;
        const auto from=last;
        for(int i=1;i<=steps;i++){
            auto delay=start+std::chrono::milliseconds(2*i)-std::chrono::steady_clock::now();
            if(delay>std::chrono::steady_clock::duration::zero()){
                LARGE_INTEGER due;
                due.QuadPart=-std::max<long long>(1,std::chrono::duration_cast<std::chrono::nanoseconds>(delay).count()/100);
                if(!SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)) return HRESULT_FROM_WIN32(GetLastError());
                if(WaitForSingleObject(timer,30)!=WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            }
            std::array<float,32> values{};
            auto hr=owned->GetAllVolumes(count,values.data());
            if(FAILED(hr)) return hr;
            float t=i==steps?1.0f:0.5f-0.5f*std::cos(3.14159265f*i/steps);
            for(UINT j=0;j<count;j++){
                if(std::abs(values[j]-last[j])>0.0001f) return S_FALSE; // external change
                values[j]=up?from[j]*(1-t)+original[j]*t:original[j]*(1-t);
            }
            hr=owned->SetAllVolumes(count,values.data(),nullptr);
            if(FAILED(hr)) return hr;
            last=values;
        }
        return S_OK;
    }
    bool release(){
        if(!owned) return true;
        auto hr=ramp(true);
        if(FAILED(hr)) hr=owned->SetAllVolumes(count,original.data(),nullptr);
        mediaLog.line("fade release result=%08X duration=%llums",unsigned(hr),GetTickCount64()-since);
        if(SUCCEEDED(hr)){owned=nullptr;return true;}
        return false;
    }
    DWORD timeout() const{
        if(!owned) return INFINITE;
        auto now=GetTickCount64();
        return now>=since+2000?0:DWORD(since+2000-now);
    }
    void expire(){
        if(timeout()==0 && !release()) since=GetTickCount64();
    }
    ~SessionFade(){release();}
};
