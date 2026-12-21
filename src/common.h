#pragma once
#define _WIN32_WINNT 0x0A00
#define UNICODE
#define _UNICODE
#define NOMINMAX
#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <taskschd.h>
#include <evntrace.h>
#include <evntcons.h>
#include <shlobj.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <mmdeviceapi.h>
#include <cstdio>
#include <conio.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <string>
#include <vector>
#include "button.h"
#include "codec.h"

using std::wstring;
#ifndef EARPODS_COMMIT
#define EARPODS_COMMIT unknown
#endif
#define PODS_STRING_IMPL(x) #x
#define PODS_STRING(x) PODS_STRING_IMPL(x)
constexpr char buildCommit[]="#" PODS_STRING(EARPODS_COMMIT);

constexpr auto taskPrefix=L"EarPodsRemote-";
constexpr auto sectionName=L"Local\\EarPodsRemote.State.v8";
constexpr auto showName=L"Local\\EarPodsRemote.Menu.v4";
constexpr auto stopName=L"Local\\EarPodsRemote.Stop.v4";
constexpr auto regPath=L"SOFTWARE\\EarPodsRemote";
constexpr const wchar_t* actions[]={L"Отключено",L"Play / Pause",L"Next",L"Previous",L"Stop",L"Вкл/выкл громкость ±"};
constexpr const wchar_t* kinds[]={L"DOWN",L"UP",L"SINGLE",L"DOUBLE",L"TRIPLE",L"HOLD",L"Сброс"};

struct Handle {
    HANDLE h{};
    Handle(HANDLE value=nullptr):h(value){}
    Handle(const Handle&)=delete;
    ~Handle(){ reset(); }
    void reset(HANDLE value=nullptr){ if(h) CloseHandle(h); h=value; }
    operator HANDLE() const { return h; }
};
wstring self(){
    wchar_t path[32768]{};
    GetModuleFileNameW(nullptr,path,32768);
    return path;
}
wstring folder(){
    PWSTR p=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&p))) return {};
    wstring dir=p; CoTaskMemFree(p);
    return dir+L"\\Programs\\EarPodsRemote";
}
wstring installed(){ return folder()+L"\\EarPodsRemote.exe"; }
// Older layouts omit trailing settings. Keep defaults for missing fields.
inline Settings decodeSettings(const int* data,DWORD size){
    Settings cfg;
    if(size<sizeof cfg.v || size>sizeof cfg || size%sizeof(int)) return {};
    memcpy(&cfg,data,size);
    if(cfg.volumeStep<1 || cfg.volumeStep>Settings::maxVolumeStep) cfg.volumeStep=Settings{}.volumeStep;
    // Migrate an unassigned hold once. A later explicit Off stays off.
    if(size<sizeof cfg && (cfg.v[3]==0 || cfg.v[3]==toggleVolume)){
        cfg.v[3]=toggleVolume;
        cfg.v[5]=4000;
    }
    return cfg.valid()?cfg:Settings{};
}
Settings settings(){
    int data[sizeof(Settings)/sizeof(int)]{};
    DWORD size=sizeof data;
    if(RegGetValueW(HKEY_CURRENT_USER,regPath,L"Settings",RRF_RT_REG_BINARY,nullptr,data,&size)) return {};
    return decodeSettings(data,size);
}
inline Codec identifyCodec(const wchar_t* id){
    if(wcsstr(id,L"VEN_10EC&DEV_0255&SUBSYS_10251434")) return Codec::acer255;
    if(wcsstr(id,L"VEN_10EC&DEV_0294")) return Codec::alc294;
    return Codec::unknown;
}
wstring driver(Codec* codec=nullptr){
    if(codec) *codec=Codec::unknown;
    ULONG len=0;
    constexpr ULONG flags=CM_GETIDLIST_FILTER_PRESENT|CM_GETIDLIST_FILTER_ENUMERATOR;
    if(CM_Get_Device_ID_List_SizeW(&len,L"HDAUDIO",flags)!=CR_SUCCESS) return {};
    std::vector<wchar_t> list(len);
    if(CM_Get_Device_ID_ListW(L"HDAUDIO",list.data(),len,flags)!=CR_SUCCESS) return {};
    for(auto p=list.data();*p;p+=wcslen(p)+1){
        auto found=identifyCodec(p);
        if(found==Codec::unknown) continue;
        DEVINST id; DEVPROPTYPE type;
        wchar_t ver[128]{}; ULONG size=sizeof ver;
        if(!CM_Locate_DevNodeW(&id,p,0) &&
           !CM_Get_DevNode_PropertyW(id,&DEVPKEY_Device_DriverVersion,&type,(PBYTE)ver,&size,0)){
            if(codec) *codec=found;
            return ver;
        }
    }
    return {};
}
inline bool knownDriver(Codec codec,const wstring& version){
    return (codec==Codec::acer255 && version==L"6.0.9003.1") ||
           (codec==Codec::alc294 && (version==L"6.0.9882.1" || version==L"6.0.9888.1"));
}

struct Entry {
    SYSTEMTIME time;
    Kind kind;
    int action,held;
    double delay;
    ULONGLONG created;
};
struct State {
    DWORD pid,session,error,mediaError,lost,presses;
    bool active;
    unsigned candidates, lastValue, lastId;
    GUID lastProvider;
    uint64_t total;
    bool volumeReady;
    unsigned char volumeMode;
    unsigned volumeUp,volumeDown,repeats;
};
// Read-only snapshots for the status command.
struct Shared { volatile LONG revision; State data; };

struct Mapping {
    Handle file;
    Shared* view=nullptr;
    ~Mapping(){ if(view) UnmapViewOfFile(view); }
    bool open(){
        file.reset(OpenFileMappingW(FILE_MAP_READ,FALSE,sectionName));
        if(!file) return false;
        view=(Shared*)MapViewOfFile(file,FILE_MAP_READ,0,0,sizeof(Shared));
        return view!=nullptr;
    }
    bool read(State& s){
        if(!view && !open()) return false;
        for(int i=0;i<10;i++){
            LONG a=view->revision;
            MemoryBarrier();
            if(!(a&1)){
                memcpy(&s,&view->data,sizeof s);
                MemoryBarrier();
                if(a==view->revision) return true;
            }
            Sleep(1);
        }
        return false;
    }
};
