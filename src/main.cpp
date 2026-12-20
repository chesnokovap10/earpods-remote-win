#include "playback.h"
#include "manager.h"
#include "runtime.h"
#include <psapi.h>
#include <cstdarg>
#include <io.h>

bool pending(){
    wchar_t file[1024]{}; DWORD size=sizeof file;
    if(RegGetValueW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Services\\IntcAzAudAddService",
        L"ImagePath",RRF_RT_REG_SZ,nullptr,file,&size)) return false;
    LPVOID list[2048]{};
    if(!EnumDeviceDrivers(list,sizeof list,&size)) return false;
    for(auto p:list){
        if(!p) break;
        wchar_t name[1024]{};
        if(GetDeviceDriverBaseNameW(p,name,1024) && !_wcsicmp(name,L"RTKVHD64.sys")
           && GetDeviceDriverFileNameW(p,name,1024)) return _wcsicmp(name,file)!=0;
    }
    return false;
}
HANDLE consoleOutput=nullptr, consoleInput=nullptr;
void consolePrint(const wchar_t* format,...){
    wchar_t buffer[2048]{};
    va_list args;
    va_start(args,format);
    _vsnwprintf_s(buffer,_countof(buffer),_TRUNCATE,format,args);
    va_end(args);
    DWORD written=0;
    WriteConsoleW(consoleOutput,buffer,DWORD(wcslen(buffer)),&written,nullptr);
}
void color(WORD c=7){SetConsoleTextAttribute(consoleOutput,c);}
void clear(){
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if(!GetConsoleScreenBufferInfo(consoleOutput,&info)) return;
    COORD start{0,info.srWindow.Top};
    DWORD n=info.dwSize.X*(info.srWindow.Bottom-start.Y+1),done;
    FillConsoleOutputCharacterW(consoleOutput,L' ',n,start,&done);
    FillConsoleOutputAttribute(consoleOutput,7,n,start,&done);
    SetConsoleCursorPosition(consoleOutput,start); color();
}
int key(DWORD timeout=INFINITE){
    HANDLE input=consoleInput;
    HANDLE waits[]={shutdownEvent,input};
    while(WaitForMultipleObjects(2,waits,FALSE,timeout)==WAIT_OBJECT_0+1){
        INPUT_RECORD r; DWORD n;
        if(!ReadConsoleInputW(input,&r,1,&n)) break;
        if(!n || r.EventType!=KEY_EVENT || !r.Event.KeyEvent.bKeyDown) continue;
        switch(r.Event.KeyEvent.wVirtualKeyCode){
            case VK_UP:return 328;
            case VK_DOWN:return 336;
            case VK_LEFT:return 331;
            case VK_RIGHT:return 333;
            case VK_RETURN:return 13;
            case VK_ESCAPE:return 27;
            default:return r.Event.KeyEvent.uChar.UnicodeChar;
        }
    }
    return timeout==INFINITE?27:0;
}
constexpr int upKey=328,downKey=336,leftKey=331,rightKey=333;
void pauseMenu(DWORD error=0){
    if(error){
        wchar_t buf[512]{};
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,nullptr,error,0,buf,512,nullptr);
        color(12); consolePrint(L"\n  Ошибка %lu. %ls",error,buf);
    }
    color(8); consolePrint(L"\n  Нажмите любую клавишу..."); key();
}
void header(){
    clear(); color(11);
    consolePrint(L"\n  EarPods Remote    /    0.3.6\n\n"); color();
}
void showStatus(bool enabled,HRESULT hr){
    color(running?10:7);
    consolePrint(L"  Слушатель    %ls\n",running?L"Запущен":L"Остановлен");
    color();
    consolePrint(L"  Автозапуск   %ls\n",FAILED(hr)?L"Планировщик недоступен":enabled?L"Включён":L"Отключён");
    auto ver=driver();
    consolePrint(L"  Realtek      %ls\n",ver.empty()?L"ALC294 не найден":ver.c_str());
    color(14);
    if(pending()) consolePrint(L"  Загружен другой файл драйвера. Нужна перезагрузка.\n");
    if(ver!=L"6.0.9888.1" && ver!=L"6.0.9882.1") consolePrint(L"  Версия драйвера не проверена с этой кнопкой.\n");
    color();
    auto s=snapshot();
    if(running){
        consolePrint(L"  ETW          %ls   код %lu   потери %lu\n",s.active?L"Активен":L"Ожидание",s.error,s.lost);
        consolePrint(L"  Процесс      PID %lu   сеанс %lu   код медиа %lu\n",s.pid,s.session,s.mediaError);
        if(s.error==5) consolePrint(L"  Проверьте права ETW и группу «Пользователи журналов производительности».\n");
    }
}
void printEntry(const Entry& e){
    auto t=e.time;
    color(e.action?10:7);
    consolePrint(L"  %02u:%02u:%02u.%03u    %-9ls",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,kinds[e.kind]);
    if(e.kind==Up) consolePrint(L" %4d мс",e.held);
    if(e.kind==Down || e.kind==Up) consolePrint(L"   ETW %.2f мс",e.delay);
    else if(e.kind!=Reset) consolePrint(L"  →  %ls",actions[e.action]);
    consolePrint(L"\n"); color();
}
void monitor(){
    auto s=snapshot();
    uint64_t cursor=s.total>12?s.total-12:0;
    header();
    consolePrint(L"  Мониторинг    /    Esc — назад\n\n");
    for(;;){
        s=snapshot();
        if(s.total-cursor>64) cursor=s.total-64;
        consolePrint(L"\r                                                                \r");
        while(cursor<s.total) printEntry(s.ring[cursor++%64]);
        consolePrint(L"  Нажатий %lu    потерь %lu    ETW %ls    код %lu\r",s.presses,s.lost,s.active?L"ON":L"OFF",s.error);

        if(WaitForSingleObject(shutdownEvent,0)!=WAIT_TIMEOUT) break;
        if(key(100)==27) break;
    }
}
void edit(){
    Settings c=settings(); int i=0;
    const wchar_t* labels[]={L"Один клик",L"Два клика",L"Три клика",L"Удержание",L"Интервал кликов",
        L"Порог удержания",L"Антидребезг",L"Интервал ETW",L"Логирование",L"Сохранить",L"Значения по умолчанию",L"Назад"};
    for(;;){
        header();
        for(int j=0;j<12;j++){
            color(i==j?11:7);
            consolePrint(L"  %lc %-25ls",i==j?L'›':L' ',labels[j]);
            if(j<4) consolePrint(L"  %ls",actions[c.v[j]]);
            else if(j<8) consolePrint(L"  %d мс",c.v[j]);
            else if(j==8) consolePrint(L"  %ls",c.logging?L"Вкл":L"Выкл");
            consolePrint(L"\n");
        }
        color(8); consolePrint(L"\n  ↑↓ Выбор    ←→ Изменить    Enter Принять    Esc Отмена\n");
        int k=key();
        if(k==27 || (k==13 && i==11)) return;
        if(k==upKey) i=(i+11)%12;
        if(k==downKey) i=(i+1)%12;
        if(i<8 && (k==leftKey || k==rightKey || k==13)){
            c.v[i]+=(k==leftKey?-1:1)*c.step[i];
            if(c.v[i]>c.hi[i]) c.v[i]=c.lo[i];
            if(c.v[i]<c.lo[i]) c.v[i]=c.hi[i];
        }
        if(i==8 && (k==leftKey || k==rightKey || k==13)) c.logging=!c.logging;
        if(k==13 && i==10) c={};
        if(k==13 && i==9){
            auto rc=saveSettings(c);
            if(!rc && running){
                loggingEnabled=c.logging!=0;
                SetEvent(wake);
                SetEvent(refresh);
            }
            if(rc) pauseMenu(rc);
            else return;
        }
    }
}

void menu(){
    Scheduler tasks;
    const wchar_t* items[]={L"Включить автозапуск",L"Отключить автозапуск",L"Запустить слушатель",
        L"Остановить слушатель",L"Перезапустить слушатель",L"Настройки",L"Мониторинг нажатий",
        L"Диагностика",L"Закрыть меню",L"Завершить программу"};
    int i=running?6:2;
    bool enabled=false;
    HRESULT hr=tasks.status(enabled);
    while(WaitForSingleObject(shutdownEvent,0)==WAIT_TIMEOUT){
        header(); showStatus(enabled,hr);
        bool allowed[]={!enabled,enabled,!running,running,running,true,running,true,true,true};
        if(!allowed[i]) i=running?6:2;
        consolePrint(L"\n");
        for(int j=0;j<10;j++){
            color(!allowed[j]?8:i==j?11:7);
            consolePrint(L"  %lc %ls\n",j==i?L'›':L' ',items[j]);
        }
        color(7); consolePrint(L"\n  ↑↓ Выбор    Enter Выполнить    Esc Закрыть меню\n");

        int k=key();
        if(k==27 || (k==13 && i==8)) return;
        if(k==upKey || k==downKey){
            do{i=(i+(k==upKey?9:1))%10;}while(!allowed[i]);
        }
        if(k!=13) continue;
        if(i==9){ SetEvent(shutdownEvent); return; }
        if(i<2){
            auto rc=tasks.configure(i==0);
            if(FAILED(rc)) pauseMenu(rc);
            hr=tasks.status(enabled);
            i=running?6:2;
        }else if(i<=4){
            if(i!=2) stopListening();
            if(i!=3){
                startListening();
                for(int n=0;n<100;n++){
                    auto st=snapshot();
                    if(st.active || st.error) break;
                    Sleep(15);
                }
            }
            i=running?6:2;
        }else if(i==5) edit();
        else if(i==6) monitor();
        else {
            header(); hr=tasks.status(enabled); showStatus(enabled,hr);
            auto c=settings();
            consolePrint(L"\n  Интервал кликов %d мс, удержание %d мс, ETW %d мс\n",c.v[4],c.v[5],c.v[7]);
            consolePrint(L"  Программа    %ls\n",self().c_str());
            consolePrint(L"  Задача       %ls\n",tasks.name.c_str());
            auto s=snapshot();
            consolePrint(L"  Нажатий %lu, сообщений с кодами DOWN/UP %u\n",s.presses,s.candidates);
            if(s.candidates){
                wchar_t guid[40]; StringFromGUID2(s.lastProvider,guid,40);
                consolePrint(L"  %ls   ID %u   0x%08X\n",guid,s.lastId,s.lastValue);
            }
            consolePrint(L"  Логирование  %ls\n",c.logging?L"Вкл":L"Выкл");
            consolePrint(L"  Журнал       %ls\n",mediaLogPath().c_str());
            if(c.logging && logError.load()) consolePrint(L"  Ошибка журнала %lu\n",logError.load());
            if(FAILED(hr)) pauseMenu(hr);
            else if(GetFileAttributesW(mediaLogPath().c_str())==INVALID_FILE_ATTRIBUTES) pauseMenu();
            else {
                color(8); consolePrint(L"\n  Enter — открыть журнал    Esc — назад\n");
                if(key()==13){
                    auto rc=(INT_PTR)ShellExecuteW(nullptr,L"open",L"notepad.exe",
                        (L"\""+mediaLogPath()+L"\"").c_str(),nullptr,SW_SHOWNORMAL);
                    if(rc<=32) pauseMenu(DWORD(rc));
                }
            }
        }
    }
}

Handle menuDone;
BOOL WINAPI consoleControl(DWORD type){
    if(type==CTRL_C_EVENT || type==CTRL_BREAK_EVENT) return TRUE;
    SetEvent(shutdownEvent);
    return TRUE;
}
void openMenu(){
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(AllocConsole()){
        SetConsoleCtrlHandler(consoleControl,TRUE);
        Handle out=CreateFileW(L"CONOUT$",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr,OPEN_EXISTING,0,nullptr);
        Handle in=CreateFileW(L"CONIN$",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr,OPEN_EXISTING,0,nullptr);
        consoleOutput=out;
        consoleInput=in;
        DWORD mode=0;
        if(GetConsoleMode(in,&mode)) SetConsoleMode(in,(mode|ENABLE_EXTENDED_FLAGS)&~ENABLE_QUICK_EDIT_MODE);
        SetConsoleTitleW(L"EarPods Remote");
        if(auto window=GetConsoleWindow()){
            if(auto sys=GetSystemMenu(window,FALSE)) DeleteMenu(sys,SC_CLOSE,MF_BYCOMMAND);
            ShowWindow(window,SW_SHOW);
            SetForegroundWindow(window);
        }
        CONSOLE_CURSOR_INFO cursor{20,FALSE};
        SetConsoleCursorInfo(consoleOutput,&cursor);
        menu();

        FreeConsole();
    }

    if(!running) SetEvent(shutdownEvent);
    CoUninitialize();
    SetEvent(menuDone);
}

int run(bool background){
    // Use a per-session singleton. A second launch only signals the existing process.
    Handle instance=CreateMutexW(nullptr,FALSE,L"Local\\EarPodsRemote.Instance");
    if(!instance) return GetLastError();
    if(GetLastError()==ERROR_ALREADY_EXISTS){
        if(background) return 0;
        for(int n=0;n<50;n++){
            Handle event=OpenEventW(EVENT_MODIFY_STATE,FALSE,showName);
            if(event){
                Mapping m; State s{};
                if(m.read(s) && s.pid) AllowSetForegroundWindow(s.pid);
                SetEvent(event); return 0;
            }
            Sleep(20);
        }
        return ERROR_TIMEOUT;
    }
    quit.reset(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    refresh.reset(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    wake.reset(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    shutdownEvent.reset(CreateEventW(nullptr,TRUE,FALSE,stopName));
    showMenu.reset(CreateEventW(nullptr,FALSE,!background,showName));
    menuDone.reset(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    if(!quit || !refresh || !wake || !shutdownEvent || !showMenu || !menuDone) return ERROR_NO_SYSTEM_RESOURCES;
    Mapping map;
    map.file.reset(CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Shared),sectionName));
    if(!map.file) return GetLastError();
    map.view=(Shared*)MapViewOfFile(map.file,FILE_MAP_WRITE,0,0,sizeof(Shared));
    if(!map.view) return GetLastError();
    shared=map.view;
    state.pid=GetCurrentProcessId(); publish();
    WNDCLASSW cls{};
    cls.hInstance=GetModuleHandleW(nullptr); cls.lpfnWndProc=notices;
    cls.lpszClassName=L"EarPodsRemote.Notices";
    if(!RegisterClassW(&cls)) return GetLastError();
    auto window=CreateWindowExW(WS_EX_TOOLWINDOW,cls.lpszClassName,L"",WS_POPUP,0,0,0,0,nullptr,nullptr,cls.hInstance,nullptr);
    if(!window) return GetLastError();
    WTSRegisterSessionNotification(window,NOTIFY_FOR_THIS_SESSION);
    IMMDeviceEnumerator* devices=nullptr;
    auto endpoints=new Endpoints;
    if(SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&devices))))
        devices->RegisterEndpointNotificationCallback(endpoints);
    if(background) startListening();
    std::jthread ui;
    HANDLE events[]={shutdownEvent,menuDone,showMenu};
    for(;;){
        DWORD rc=MsgWaitForMultipleObjects(3,events,FALSE,INFINITE,QS_ALLINPUT);
        if(rc==0 || rc==WAIT_FAILED) break;
        if(rc==1 && ui.joinable()) ui.join();
        if(rc==2){
            if(!ui.joinable()) ui=std::jthread(openMenu);
            else if(auto console=GetConsoleWindow()){
                ShowWindowAsync(console,SW_RESTORE);
                SetForegroundWindow(console);
            }
        }
        if(rc==3){
            MSG msg;
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){
                TranslateMessage(&msg); DispatchMessageW(&msg);
            }
        }
    }
    SetEvent(shutdownEvent);
    if(ui.joinable()) ui.join();
    stopListening();
    if(devices){devices->UnregisterEndpointNotificationCallback(endpoints); devices->Release();}
    endpoints->Release();
    WTSUnRegisterSessionNotification(window);
    DestroyWindow(window);
    return 0;
}
int wmain(int argc,wchar_t**argv){
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(argc==1) return run(false);
    if(argc!=2) return ERROR_INVALID_PARAMETER;
    wstring op=argv[1];
    if(op==L"--background") return run(true);
    if(op==L"--stop"){
        Handle event=OpenEventW(EVENT_MODIFY_STATE,FALSE,stopName);
        if(!event) return GetLastError();
        return SetEvent(event)?0:GetLastError();
    }
    Scheduler scheduler;
    if(op==L"--enable" || op==L"--disable") return scheduler.configure(op==L"--enable");
    if(op==L"--status"){
        if(AttachConsole(ATTACH_PARENT_PROCESS) && _fileno(stdout)<0){
            FILE* file=nullptr; _wfreopen_s(&file,L"CONOUT$",L"w",stdout);
        }
        Mapping m; State s{};
        bool ok=m.read(s),enabled=false;
        auto hr=scheduler.status(enabled);
        printf("driver=%ls pending=%d autostart=%d taskError=%08lX PID=%lu mapped=%d ETW=%d error=%lu mediaError=%lu presses=%lu lost=%lu logging=%d\n",
            driver().c_str(),pending(),enabled,(unsigned long)hr,s.pid,ok,s.active,s.error,s.mediaError,s.presses,s.lost,settings().logging);
        if(s.candidates){
            wchar_t guid[40]; StringFromGUID2(s.lastProvider,guid,40);
            printf("candidates=%u provider=%ls id=%u value=%08X\n",s.candidates,guid,s.lastId,s.lastValue);
        }
        return 0;
    }
    if(op==L"--player"){
        auto manager=openManager();
        MediaSession current{nullptr};
        bool playing=false;
        try{
            if(manager) current=manager.GetCurrentSession();
            if(current) playing=current.GetPlaybackInfo().PlaybackStatus()==MediaStatus::Playing;
        }catch(const winrt::hresult_error& e){mediaException("player",e);}
        printf("manager=%d session=%d playing=%d\n",bool(manager),bool(current),playing);
        return 0;
    }
    return ERROR_INVALID_PARAMETER;
}
