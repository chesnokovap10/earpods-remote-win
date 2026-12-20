#pragma once
#include "common.h"
#include <cstdarg>

inline const wstring& mediaLogPath(){
    static const wstring path=[]()->wstring{
        PWSTR raw=nullptr;
        if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&raw))) return {};
        wstring dir=raw; CoTaskMemFree(raw);
        dir+=L"\\EarPodsRemote";
        CreateDirectoryW(dir.c_str(),nullptr);
        return dir+L"\\media.log";
    }();
    return path;
}
inline std::atomic<DWORD> logError{0};
inline std::atomic<bool> loggingEnabled{false};

// Only the playback thread writes. Buffer until dispatch is complete so the
// first key is never delayed by opening a log file.
struct MediaLog {
    std::string pending;
    unsigned long long seq=0;
    void line(const char* fmt,...){
        if(!loggingEnabled) return;
        SYSTEMTIME t; GetLocalTime(&t);
        char prefix[112],text[1024]{};
        sprintf_s(prefix,"%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu #%llu ",
            t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,
            GetCurrentProcessId(),seq);
        va_list args;
        va_start(args,fmt);
        _vsnprintf_s(text,sizeof text,_TRUNCATE,fmt,args);
        va_end(args);
        for(char& ch:text) if(ch=='\n' || ch=='\r') ch=' ';
        pending+=prefix; pending+=text; pending+="\r\n";
    }
    void flush(){
        if(!loggingEnabled){pending.clear();return;}
        if(pending.empty()) return;
        std::string batch; batch.swap(pending);
        const auto& path=mediaLogPath();
        if(path.empty()){logError=ERROR_PATH_NOT_FOUND; return;}
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        if(GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&attr) &&
           (attr.nFileSizeHigh || attr.nFileSizeLow+batch.size()>1024*1024)){
            if(!MoveFileExW(path.c_str(),(path+L".1").c_str(),MOVEFILE_REPLACE_EXISTING)){
                logError=GetLastError(); return;
            }
        }
        HANDLE raw=CreateFileW(path.c_str(),FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                               nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(raw==INVALID_HANDLE_VALUE){logError=GetLastError();return;}
        Handle file(raw);
        DWORD written=0;
        if(!WriteFile(file,batch.data(),DWORD(batch.size()),&written,nullptr)) logError=GetLastError();
        else logError=written==batch.size()?0:ERROR_WRITE_FAULT;
    }
};
inline thread_local MediaLog mediaLog;
constexpr const char* actionName[]={"off","PlayPause","Next","Previous","Stop"};
constexpr const char* gestureName[]={"DOWN","UP","SINGLE","DOUBLE","TRIPLE","HOLD","RESET","FIRST","COMMIT"};
