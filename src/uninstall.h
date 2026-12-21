#pragma once
#include "common.h"

namespace uninstall {
inline bool absent(DWORD rc){
    return rc==ERROR_FILE_NOT_FOUND || rc==ERROR_PATH_NOT_FOUND;
}

// The installed image may stay locked until our last thread exits. Use the
// system PowerShell with a fixed command and LocalAppData as working directory.
// No user path is parsed as code and no script or helper is left on disk.
inline DWORD afterExit(const wstring& base,Handle& child){
    wchar_t system[MAX_PATH]{};
    if(!GetSystemDirectoryW(system,MAX_PATH)) return GetLastError();
    wstring shell=wstring(system)+L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    wstring cmd=L"powershell.exe -NoLogo -NoProfile -NonInteractive -Command \""
        L"$ErrorActionPreference='Stop'; $p=Get-Process -Id "+std::to_wstring(GetCurrentProcessId())+
        LR"ps( -ErrorAction SilentlyContinue
try {
    if ($p -and !$p.WaitForExit(30000)) { throw 'Timeout' }
    $parent=[IO.Path]::Combine([Environment]::CurrentDirectory,'Programs')
    $dir=[IO.Path]::Combine($parent,'EarPodsRemote')
    if (![IO.Directory]::Exists($dir)) { exit 0 }
    foreach ($d in @($parent,$dir)) {
        if ([IO.File]::GetAttributes($d) -band [IO.FileAttributes]::ReparsePoint) { throw $d }
    }
    [IO.File]::Delete([IO.Path]::Combine($dir,'EarPodsRemote.exe'))
    if (![IO.Directory]::GetFileSystemEntries($dir).Length) { [IO.Directory]::Delete($dir) }
} catch {
    Add-Type -AssemblyName System.Windows.Forms
    [void][Windows.Forms.MessageBox]::Show(('Не удалось завершить удаление. '+$_.Exception.Message),'EarPods Remote')
    exit 1
}")ps";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if(!CreateProcessW(shell.c_str(),cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
                       nullptr,base.c_str(),&si,&pi)) return GetLastError();
    CloseHandle(pi.hThread);
    child.reset(pi.hProcess);
    return ERROR_SUCCESS;
}

inline DWORD removeFile(const wstring& path){
    if(DeleteFileW(path.c_str())) return ERROR_SUCCESS;
    auto rc=GetLastError();
    return absent(rc)?ERROR_SUCCESS:rc;
}
inline DWORD removeEmpty(const wstring& path){
    if(RemoveDirectoryW(path.c_str())) return ERROR_SUCCESS;
    auto rc=GetLastError();
    return absent(rc) || rc==ERROR_DIR_NOT_EMPTY?ERROR_SUCCESS:rc;
}

template<class Tasks>
HRESULT clean(Tasks& tasks,const wstring& base,const wchar_t* registry,Handle& child,wstring& target){
    if(base.empty()) return E_INVALIDARG;
    auto programs=base+L"\\Programs", dir=programs+L"\\EarPodsRemote", logs=base+L"\\EarPodsRemote";
    for(auto& path:{programs,dir,logs}){
        target=path;
        auto attr=GetFileAttributesW(path.c_str());
        if(attr==INVALID_FILE_ATTRIBUTES){
            auto rc=GetLastError();
            if(!absent(rc)) return HRESULT_FROM_WIN32(rc);
        }else if(!(attr&FILE_ATTRIBUTE_DIRECTORY) || (attr&FILE_ATTRIBUTE_REPARSE_POINT))
            return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    }
    target=L"Задача автозапуска";
    auto hr=tasks.configure(false);
    if(FAILED(hr) && hr!=HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) return hr;

    for(auto& file:{logs+L"\\media.log.1",logs+L"\\media.log",dir+L"\\volume.bin",
                   dir+L"\\volume-ALC294.bin",dir+L"\\volume-ALC255.bin"}){
        target=file;
        if(auto rc=removeFile(file)) return HRESULT_FROM_WIN32(rc);
    }
    target=logs;
    if(auto rc=removeEmpty(logs)) return HRESULT_FROM_WIN32(rc);
    target=registry;
    auto rc=RegDeleteTreeW(HKEY_CURRENT_USER,registry);
    if(rc && !absent(rc)) return HRESULT_FROM_WIN32(rc);

    target=dir+L"\\EarPodsRemote.exe";
    if(!_wcsicmp(target.c_str(),self().c_str()))
        return HRESULT_FROM_WIN32(afterExit(base,child));
    if(auto err=removeFile(target)) return HRESULT_FROM_WIN32(err);
    target=dir;
    return HRESULT_FROM_WIN32(removeEmpty(dir));
}
} // namespace uninstall
