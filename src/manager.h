#pragma once
#include "common.h"
#include <winrt/base.h>

wstring userSid(){
    Handle token;
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token.h)) return {};
    alignas(TOKEN_USER) BYTE buf[512]; DWORD len;
    if(!GetTokenInformation(token,TokenUser,buf,sizeof buf,&len)) return {};
    LPWSTR raw=nullptr;
    if(!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf)->User.Sid,&raw)) return {};
    wstring sid=raw; LocalFree(raw); return sid;
}
struct Bstr {
    BSTR value;
    explicit Bstr(const wstring& s):value(SysAllocString(s.c_str())){}
    Bstr(const Bstr&)=delete;
    ~Bstr(){SysFreeString(value);}
    operator BSTR() const{return value;}
};
wstring xmlEscape(const wstring& s){
    wstring result;
    for(wchar_t ch:s){
        if(ch==L'&') result+=L"&amp;";
        else if(ch==L'<') result+=L"&lt;";
        else if(ch==L'>') result+=L"&gt;";
        else result+=ch;
    }
    return result;
}
struct Scheduler {
    winrt::com_ptr<ITaskFolder> root;
    wstring sid=userSid(), name=taskPrefix+sid;
    HRESULT connect(){
        if(root) return S_OK;
        if(sid.empty()) return E_ACCESSDENIED;
        winrt::com_ptr<ITaskService> scheduler;
        auto hr=CoCreateInstance(CLSID_TaskScheduler,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(scheduler.put()));
        if(FAILED(hr)) return hr;
        VARIANT empty{};
        hr=scheduler->Connect(empty,empty,empty,empty);
        if(FAILED(hr)) return hr;
        return scheduler->GetFolder(Bstr(L"\\"),root.put());
    }
    HRESULT status(bool& enabled){
        enabled=false;
        auto hr=connect();
        if(FAILED(hr)) return hr;
        winrt::com_ptr<IRegisteredTask> task;
        hr=root->GetTask(Bstr(name),task.put());
        if(hr==HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) return S_OK;
        if(FAILED(hr)) return hr;
        VARIANT_BOOL value=VARIANT_FALSE;
        hr=task->get_Enabled(&value);
        enabled=value==VARIANT_TRUE;
        return hr;
    }
    HRESULT configure(bool enable){
        auto hr=connect();
        if(FAILED(hr)) return hr;
        if(!enable) return root->DeleteTask(Bstr(name),0);
        auto dir=folder(),exe=installed();
        if(dir.empty()) return E_FAIL;
        auto rc=SHCreateDirectoryExW(nullptr,dir.c_str(),nullptr);
        if(rc && rc!=ERROR_ALREADY_EXISTS && rc!=ERROR_FILE_EXISTS) return HRESULT_FROM_WIN32(rc);
        if(_wcsicmp(self().c_str(),exe.c_str()) && !CopyFileW(self().c_str(),exe.c_str(),FALSE))
            return HRESULT_FROM_WIN32(GetLastError());
        wstring xml=LR"(<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
<RegistrationInfo><Description>EarPods Remote</Description></RegistrationInfo>
<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>)"+sid+LR"(</UserId></LogonTrigger></Triggers>
<Principals><Principal id="User"><UserId>)"+sid+LR"(</UserId><LogonType>InteractiveToken</LogonType>
<RunLevel>LeastPrivilege</RunLevel></Principal></Principals>
<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
<AllowHardTerminate>false</AllowHardTerminate><StartWhenAvailable>true</StartWhenAvailable>
<AllowStartOnDemand>true</AllowStartOnDemand><Enabled>true</Enabled>
<ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
<RestartOnFailure><Interval>PT1M</Interval><Count>3</Count></RestartOnFailure></Settings>
<Actions Context="User"><Exec><Command>)"+xmlEscape(exe)+LR"(</Command>
<Arguments>--background</Arguments></Exec></Actions></Task>)";
        Bstr account(sid);
        VARIANT user{},empty{};
        user.vt=VT_BSTR; user.bstrVal=account;
        winrt::com_ptr<IRegisteredTask> created;
        return root->RegisterTask(Bstr(name),Bstr(xml),TASK_CREATE_OR_UPDATE,user,empty,
            TASK_LOGON_INTERACTIVE_TOKEN,empty,created.put());
    }
};
DWORD saveSettings(const Settings& cfg){
    if(!cfg.valid()) return ERROR_INVALID_PARAMETER;
    HKEY key;
    auto rc=RegCreateKeyExW(HKEY_CURRENT_USER,regPath,0,nullptr,0,KEY_SET_VALUE,nullptr,&key,nullptr);
    if(rc) return rc;
    rc=RegSetValueExW(key,L"Settings",0,REG_BINARY,(BYTE*)&cfg,sizeof cfg);
    RegCloseKey(key);
    return rc;
}
