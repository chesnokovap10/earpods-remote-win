#pragma once
#include "media_log.h"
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

MediaManager openManager(){
    try{
        return MediaManager::RequestAsync().get();
    }catch(const winrt::hresult_error& e){mediaException("manager-init",e);return nullptr;}
}

DWORD shellCommand(WORD command,const char* name){
    HWND shell=GetShellWindow();
    DWORD error=ERROR_INVALID_WINDOW_HANDLE;
    if(shell){
        // The shell can return zero even when it handles the command. Never retry a toggle.
        DWORD_PTR result{};
        SetLastError(ERROR_SUCCESS);
        if(SendMessageTimeoutW(shell,WM_APPCOMMAND,reinterpret_cast<WPARAM>(shell),
                MAKELPARAM(0,command),SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,500,&result))
            error=ERROR_SUCCESS;
        else if(!(error=GetLastError())) error=ERROR_TIMEOUT;
    }
    mediaLog.line("WM_APPCOMMAND action=%s error=%lu",name,error);
    return error;
}

// Remember the original session for the duration of a click series.
struct FirstClick {
    MediaSession target{nullptr};
    bool sent=false, playing=false;

    void clear(){ target=nullptr; sent=false; }
    void capture(const MediaManager& manager){
        clear();
        if(!manager) return;
        try{
            auto session=manager.GetCurrentSession();
            if(!session) return;
            auto state=session.GetPlaybackInfo().PlaybackStatus();
            if(state!=MediaStatus::Playing && state!=MediaStatus::Paused &&
               state!=MediaStatus::Stopped) return;
            playing=state==MediaStatus::Playing;
            target=session;
        }catch(const winrt::hresult_error& e){mediaException("capture",e);}
    }
    void restore(){
        if(!sent) return;
        sent=false;
        if(!target){
            shellCommand(APPCOMMAND_MEDIA_PLAY_PAUSE,"UndoPlayPause");
            return;
        }
        auto session=target;
        target=nullptr;
        try{
            auto op=playing ? session.TryPlayAsync() : session.TryPauseAsync();
            auto status=op.wait_for(std::chrono::milliseconds(120));
            bool pending=status==winrt::Windows::Foundation::AsyncStatus::Started;
            mediaLog.line("restore=%s result=%s",playing?"Play":"Pause",
                          pending?"pending":op.GetResults()?"accepted":"rejected");
        }catch(const winrt::hresult_error& e){mediaException("restore",e);}
    }
};

// Chrome drops its media session between tracks. Keep the player thread
// responsive while waiting for the replacement to settle.
struct TrackPanel {
    MediaManager manager{nullptr};
    winrt::hstring source;
    ULONGLONG deadline=0,stable=0;
    bool gap=false;

    void poll(){
        auto now=GetTickCount64();
        if(now>=deadline){manager=nullptr;return;}
        try{
            auto session=manager.GetCurrentSession();
            if(!session){gap=true; stable=0; return;}
            if(session.SourceAppUserModelId()!=source){manager=nullptr;return;}
            auto status=session.GetPlaybackInfo().PlaybackStatus();
            if(status==MediaStatus::Closed){gap=true;stable=0;return;}
            if(!gap || status!=MediaStatus::Playing){stable=0;return;}
            if(!stable){stable=now;return;}
            if(now-stable<150) return;
            manager=nullptr;
            // PLAY (not PLAY_PAUSE) leaves the already playing track running.
            shellCommand(APPCOMMAND_MEDIA_PLAY,"ShowPlaying");
        }catch(const winrt::hresult_error& e){mediaException("panel",e);stable=0;}
    }
};

DWORD sendMediaCommand(int action,const MediaWatch* watch,TrackPanel& panel){
    // Avoid opening the shell flyout just as a browser replaces its media session.
    if(action==2 || action==3){
        bool submitted=false;
        try{
            auto manager=watch && watch->manager ? watch->manager : openManager();
            auto session=manager ? manager.GetCurrentSession() : MediaSession{nullptr};
            if(session && session.SourceAppUserModelId()==L"chrome.exe"){
                auto controls=session.GetPlaybackInfo().Controls();
                bool next=action==2;
                if(next ? controls.IsNextEnabled() : controls.IsPreviousEnabled()){
                    auto source=session.SourceAppUserModelId();
                    auto op=next ? session.TrySkipNextAsync() : session.TrySkipPreviousAsync();
                    submitted=true;
                    auto status=op.wait_for(std::chrono::milliseconds(400));
                    bool pending=status==winrt::Windows::Foundation::AsyncStatus::Started;
                    bool accepted=pending || op.GetResults();
                    mediaLog.line("GSMTC action=%s result=%s",actionName[action],
                                  pending?"pending":accepted?"accepted":"rejected");
                    if(accepted){
                        panel={manager,source,GetTickCount64()+3000};
                        return ERROR_SUCCESS;
                    }
                }
            }
        }catch(const winrt::hresult_error& e){
            mediaException("skip",e);
            // After submission the track may have changed even if the session closed.
            if(submitted) return ERROR_GEN_FAILURE;
        }
    }

    constexpr WORD commands[]={0,APPCOMMAND_MEDIA_PLAY_PAUSE,APPCOMMAND_MEDIA_NEXTTRACK,
                               APPCOMMAND_MEDIA_PREVIOUSTRACK,APPCOMMAND_MEDIA_STOP};
    return shellCommand(commands[action],actionName[action]);
}
