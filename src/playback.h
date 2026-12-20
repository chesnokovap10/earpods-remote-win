#pragma once
#include "media_log.h"
#include "session_audio.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <memory>
#include <chrono>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>

namespace media=winrt::Windows::Media::Control;
using MediaSession=media::GlobalSystemMediaTransportControlsSession;
using MediaManager=media::GlobalSystemMediaTransportControlsSessionManager;
using MediaStatus=media::GlobalSystemMediaTransportControlsSessionPlaybackStatus;

const char* statusName(MediaStatus value){
    switch(value){
    case MediaStatus::Closed:return "Closed";
    case MediaStatus::Opened:return "Opened";
    case MediaStatus::Changing:return "Changing";
    case MediaStatus::Stopped:return "Stopped";
    case MediaStatus::Playing:return "Playing";
    case MediaStatus::Paused:return "Paused";
    default:return "Unknown";
    }
}
void mediaException(const char* operation,const winrt::hresult_error& e){
    mediaLog.line("%s HRESULT=0x%08X",operation,unsigned(e.code().value));
}

// Notify the playback thread without making COM calls from the callback.
struct MediaWatch {
    MediaManager manager{nullptr};
    std::shared_ptr<Handle> sessions=std::make_shared<Handle>(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    std::shared_ptr<Handle> changed=std::make_shared<Handle>(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    MediaManager::CurrentSessionChanged_revoker currentToken{};
    MediaManager::SessionsChanged_revoker listToken{};
    MediaSession::PlaybackInfoChanged_revoker playToken{};
    MediaSession observed{nullptr};
    static constexpr DWORD checks[]{100,400,1200,3000};
    size_t index=std::size(checks);
    ULONGLONG anchor=0;
    explicit MediaWatch(MediaManager m):manager(m){
        if(!manager){mediaLog.line("manager=unavailable");return;}
        try{
            auto signal=[event=sessions](auto const&,auto const&) noexcept { SetEvent(*event); };
            currentToken=manager.CurrentSessionChanged(winrt::auto_revoke,signal);
            listToken=manager.SessionsChanged(winrt::auto_revoke,signal);
        }catch(const winrt::hresult_error& e){mediaException("session-subscribe",e);}
        sample("startup",true);
    }
    void arm(){anchor=GetTickCount64(); index=0;}
    DWORD timeout() const{
        if(index==std::size(checks)) return INFINITE;
        auto due=anchor+checks[index],now=GetTickCount64();
        return due>now?DWORD(due-now):0;
    }
    void sample(const char* reason,bool rebind=false){
        if(!manager) return;
        try{
            auto current=manager.GetCurrentSession();
            unsigned count=manager.GetSessions().Size();
            if(rebind || !current || !observed){
                playToken.revoke();
                observed=current;
                if(observed) try{
                    playToken=observed.PlaybackInfoChanged(winrt::auto_revoke,
                        [event=changed](auto const&,auto const&) noexcept { SetEvent(*event); });
                }catch(const winrt::hresult_error& e){mediaException("playback-subscribe",e);}
            }
            if(!current){
                mediaLog.line("%s sessions=%u current=none",reason,count);
                return;
            }
            auto info=current.GetPlaybackInfo();
            auto controls=info.Controls();
            auto app=winrt::to_string(current.SourceAppUserModelId());
            mediaLog.line("%s sessions=%u current=%.160s state=%s toggle=%d play=%d pause=%d next=%d prev=%d",
                reason,count,app.c_str(),statusName(info.PlaybackStatus()),controls.IsPlayPauseToggleEnabled(),
                controls.IsPlayEnabled(),controls.IsPauseEnabled(),controls.IsNextEnabled(),controls.IsPreviousEnabled());
        }catch(const winrt::hresult_error& e){mediaException(reason,e);}
    }
    void delayed(){
        if(index==std::size(checks)) return;
        char reason[48];
        sprintf_s(reason,"after+%llums",GetTickCount64()-anchor);
        ++index;
        sample(reason);
    }
};


bool sendKey(int action){
    INPUT input[2]{};
    for(auto& k:input){
        k.type=INPUT_KEYBOARD;
        k.ki.wVk=keys[action];
        k.ki.dwFlags=KEYEVENTF_EXTENDEDKEY;
    }
    input[1].ki.dwFlags|=KEYEVENTF_KEYUP;
    SetLastError(0);
    auto sent=SendInput(2,input,sizeof(INPUT));
    auto error=sent==2?0UL:GetLastError();
    mediaLog.line("SendInput action=%s sent=%u/2 error=%lu",actionName[action],sent,error);
    return sent==2;
}

struct Playback {
    MediaManager manager{nullptr};
    MediaSession original{nullptr};
    bool wasPlaying=false, toggled=false;
    SessionFade mute;
    Playback(){
        try{
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            manager=MediaManager::RequestAsync().get();
        }catch(const winrt::hresult_error& e){mediaException("manager-init",e);}
    }
    void clear(){ mute.release(); original=nullptr; wasPlaying=false; toggled=false; }
    void capture(){
        clear();
        try{
            if(!manager){mediaLog.line("before manager=unavailable");return;}
            auto current=manager.GetCurrentSession();
            if(!current){mediaLog.line("before current=none");return;}
            auto status=current.GetPlaybackInfo().PlaybackStatus();
            mediaLog.line("before state=%s",statusName(status));
            if(status==MediaStatus::Playing || status==MediaStatus::Paused || status==MediaStatus::Stopped){
                original=current;
                wasPlaying=status==MediaStatus::Playing;
            }
        }catch(const winrt::hresult_error& e){mediaException("capture",e);}
    }
    bool dispatch(const Entry& e){
        if(e.kind==First){
            capture();
            if(original && wasPlaying){
                try{
                    auto source=original.SourceAppUserModelId();
                    if(mute.begin(source.c_str())) return true;
                }catch(const winrt::hresult_error& e){mediaException("audio-match",e);}
            }
            toggled=sendKey(1);
            return toggled;
        }
        if(e.kind==Commit){
            // A paused or unsupported player already received its one toggle on DOWN.
            if(mute && original){
                restore(original,false);
                Sleep(35); // allow queued audio to drain before the fade-in
            }
            bool ok=mute.release();
            clear();
            return ok;
        }
        if(mute && (e.kind==Double || e.kind==Triple)){
            if(!e.action){clear();return true;}
            mediaLog.line("muted switch action=%s",actionName[e.action]);
            bool sent=(e.action==2 || e.action==3)?skip(original,e.action):sendKey(e.action);
            // Keep the tail of the old track silent until the player starts its transition.
            auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(120);
            if(sent && original) try{
                while(std::chrono::steady_clock::now()<deadline){
                    auto stateNow=original.GetPlaybackInfo().PlaybackStatus();
                    if(stateNow!=MediaStatus::Playing || !manager.GetCurrentSession()) break;
                    Sleep(5);
                }
            }catch(const winrt::hresult_error& e){mediaException("skip-transition",e);}
            bool ok=mute.release();
            clear();
            return sent && ok;
        }
        if(!toggled || (e.kind!=Double && e.kind!=Triple) || (e.action!=2 && e.action!=3)){
            clear();
            return sendKey(e.action);
        }
        toggled=false;
        auto target=std::exchange(original,nullptr);
        mediaLog.line("switch action=%s target=%s restore=%s",actionName[e.action],
            target?"original":"legacy",target?(wasPlaying?"Play":"Pause"):"undo-toggle");
        return switchTrack(bool(target),wasPlaying,[]{return sendKey(1);},
            [&]{return skip(target,e.action);},[&](bool play){restore(target,play);});
    }
    static bool skip(const MediaSession& target,int action){
        if(!target) return sendKey(action);
        bool sent=false;
        try{
            auto controls=target.GetPlaybackInfo().Controls();
            bool next=action==2;
            bool supported=next?controls.IsNextEnabled():controls.IsPreviousEnabled();
            mediaLog.line("GSMTC action=%s supported=%d",actionName[action],supported);
            if(supported){
                auto op=next?target.TrySkipNextAsync():target.TrySkipPreviousAsync();
                auto status=op.wait_for(std::chrono::milliseconds(400));
                if(status==winrt::Windows::Foundation::AsyncStatus::Started)
                    sent=true; // Never repeat a skip that may still complete.
                else sent=op.GetResults();
                mediaLog.line("GSMTC action=%s result=%s",actionName[action],
                    status==winrt::Windows::Foundation::AsyncStatus::Started?"pending":sent?"true":"false");
            }
        }catch(const winrt::hresult_error& e){mediaException("skip",e);}
        if(!sent){
            if(!sendKey(action)) return false;
            Sleep(45);
        }
        return true;
    }
    static void restore(const MediaSession& target,bool play){
        using namespace std::chrono;
        const auto start=steady_clock::now();
        const auto deadline=start+milliseconds(150);
        const auto desired=play?MediaStatus::Playing:MediaStatus::Paused;
        try{
            mediaLog.line("before skip: restore=%s",play?"Play":"Pause");
            auto op=play?target.TryPlayAsync():target.TryPauseAsync();
            bool resolved=false;
            for(;;){
                if(!resolved && op.Status()!=winrt::Windows::Foundation::AsyncStatus::Started){
                    resolved=true;
                    bool accepted=op.GetResults();
                    mediaLog.line("restore result=%s",accepted?"true":"false");
                    if(!accepted){
                        auto status=target.GetPlaybackInfo().PlaybackStatus();
                        if((play && status==MediaStatus::Paused) || (!play && status==MediaStatus::Playing)){
                            mediaLog.line("restore fallback state=%s",statusName(status));
                            sendKey(1);
                        }
                    }
                }
                auto current=target.GetPlaybackInfo().PlaybackStatus();
                auto now=steady_clock::now();
                if(current==desired || current==MediaStatus::Closed || now>=deadline){
                    mediaLog.line("restore %s state=%s waited=%lldms",
                        current==desired?"confirmed":current==MediaStatus::Closed?"closed":"timeout",
                        statusName(current),duration_cast<milliseconds>(now-start).count());
                    return;
                }
                std::this_thread::sleep_until(std::min(deadline,now+milliseconds(5)));
            }
        }catch(const winrt::hresult_error& e){mediaException("restore",e);}
    }
};
