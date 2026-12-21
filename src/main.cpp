#include "playback.h"
#include "manager.h"
#include "uninstall.h"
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
// Compose a complete menu before touching the visible console buffer.
struct MenuFrame {
    COORD size{}, cursor{};
    SMALL_RECT area{};
    WORD attr=7;
    SHORT selected=0;
    CHAR_INFO blank{};
    std::vector<CHAR_INFO> cells,previous;
    bool active=false;
    void begin(){
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if(!GetConsoleScreenBufferInfo(consoleOutput,&info)) return;
        area=info.srWindow;
        size={SHORT(area.Right-area.Left+1),SHORT(area.Bottom-area.Top+1)};
        cursor={};
        attr=7;
        selected=0;
        blank.Char.UnicodeChar=L' ';
        blank.Attributes=attr;
        cells.assign(size_t(size.X)*size.Y,blank);
        active=true;
    }
    void append(const wchar_t* text){
        for(;*text;++text){
            if(*text==L'\n'){cursor.X=0; ++cursor.Y; continue;}
            if(cursor.X==size.X){cursor.X=0; ++cursor.Y;}
            if(*text==L'›') selected=cursor.Y;
            if(size_t(cursor.Y)*size.X>=cells.size())
                cells.resize(size_t(cursor.Y+1)*size.X,blank);
            auto& cell=cells[size_t(cursor.Y)*size.X+cursor.X++];
            cell.Char.UnicodeChar=*text;
            cell.Attributes=attr;
        }
    }
    void show(){
        if(!active) return;
        active=false;
        // Scroll small windows just enough to keep the highlighted item visible.
        auto offset=std::max(0,selected-size.Y+1)*size.X;
        auto visible=cells.data()+offset;
        previous.resize(size_t(size.X)*size.Y);
        auto rect=area;
        int first=0,last=size.Y-1;
        if(ReadConsoleOutputW(consoleOutput,previous.data(),size,{},&rect) &&
           rect.Right==area.Right && rect.Bottom==area.Bottom){
            auto same=[&](int row){
                return !memcmp(visible+row*size.X,previous.data()+row*size.X,
                               size.X*sizeof(CHAR_INFO));
            };
            while(first<=last && same(first)) ++first;
            while(last>=first && same(last)) --last;
        }
        if(first<=last){
            rect=area;
            rect.Top=SHORT(area.Top+first);
            rect.Bottom=SHORT(area.Top+last);
            WriteConsoleOutputW(consoleOutput,visible,size,{0,SHORT(first)},&rect);
        }
        // Subsequent prompts use the normal console stream.
        SetConsoleCursorPosition(consoleOutput,{area.Left,SHORT(std::min<int>(area.Bottom,area.Top+cursor.Y))});
        SetConsoleTextAttribute(consoleOutput,attr);
    }
} menuFrame;

void consolePrint(const wchar_t* format,...){
    wchar_t buffer[2048]{};
    va_list args;
    va_start(args,format);
    _vsnwprintf_s(buffer,_countof(buffer),_TRUNCATE,format,args);
    va_end(args);
    if(menuFrame.active){menuFrame.append(buffer);return;}
    DWORD written=0;
    WriteConsoleW(consoleOutput,buffer,DWORD(wcslen(buffer)),&written,nullptr);
}
void color(WORD c=7){
    if(menuFrame.active) menuFrame.attr=c;
    else SetConsoleTextAttribute(consoleOutput,c);
}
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
void header(bool buffered=false){
    if(buffered) menuFrame.begin();
    if(!menuFrame.active) clear();
    color(11);
    consolePrint(L"\n  EarPods Remote    /    %hs\n\n",buildCommit); color();
}
State showStatus(bool enabled,HRESULT hr,pods::Status volume){
    color(running?10:7);
    consolePrint(L"  Слушатель    %ls\n",running?L"Запущен":L"Остановлен");
    color();
    consolePrint(L"  Автозапуск   %ls\n",FAILED(hr)?L"Планировщик недоступен":enabled?L"Включён":L"Отключён");
    if(volume!=pods::Status::off) consolePrint(L"  Громкость ±  %ls\n",pods::description(volume));
    Codec codec;
    auto ver=driver(&codec);
    consolePrint(L"  Realtek      %ls %ls\n",codec==Codec::acer255?L"ALC255":
                 codec==Codec::alc294?L"ALC294":L"Не найден",ver.c_str());
    color(14);
    if(pending()) consolePrint(L"  Загружен другой файл драйвера. Нужна перезагрузка.\n");
    if(!knownDriver(codec,ver)) consolePrint(L"  Версия драйвера не проверена с этой кнопкой.\n");
    color();
    auto s=snapshot();
    if(running){
        consolePrint(L"  %-12ls %ls   код %lu   потери %lu\n",codec==Codec::acer255?L"RtCOM":L"ETW",s.active?L"Активен":L"Ожидание",s.error,s.lost);
        consolePrint(L"  Процесс      PID %lu   сеанс %lu   код медиа %lu\n",s.pid,s.session,s.mediaError);
        if(codec!=Codec::acer255 && s.error==5) consolePrint(L"  Проверьте права ETW и группу «Пользователи журналов производительности».\n");
    }
    return s;
}
void printEntry(const MonitorEntry& row,int width){
    const auto& e=row.event;
    auto t=e.time;
    wchar_t detail[128]{},line[256]{};
    auto label=kinds[e.kind];
    if(row.volume){
        label=row.volume>0?L"VOL +":L"VOL −";
        swprintf_s(detail,L"  %ls    %ls",row.repeat?L"повтор":L"шаг",row.sharedInput?L"UNMUTE":L"MUTE");
    }else if(e.kind==Up && e.action) swprintf_s(detail,L" %4d мс → %ls   задержка %.2f мс",e.held,actions[e.action],e.delay);
    else if(e.kind==Up) swprintf_s(detail,L" %4d мс   задержка %.2f мс",e.held,e.delay);
    else if(e.kind==Down) swprintf_s(detail,L"   задержка %.2f мс",e.delay);
    else if(e.kind==Single && !e.action) swprintf_s(detail,L"   серия завершена");
    else if(e.kind!=Reset) swprintf_s(detail,L"  →  %ls",actions[e.action]);
    swprintf_s(line,L"  %02u:%02u:%02u.%03u    %-9ls%ls",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,label,detail);
    color(row.volume?11:e.action?10:7);
    consolePrint(L"%-*ls\n",width,line);
    color();
}
void monitor(){
    struct Counters {
        DWORD presses,lost,error;
        unsigned up,down,repeats;
        bool active;
        bool operator==(const Counters&) const = default;
    } last{};
    MonitorEntry events[64];
    uint64_t cursor=0;
    int width=0;
    header();
    consolePrint(L"  Мониторинг    /    Esc — назад\n\n");
    for(;;){
        Counters now;
        uint64_t end;
        {
            std::lock_guard lock(gate);
            now={state.presses,state.lost,state.error,state.volumeUp,state.volumeDown,state.repeats,state.active};
            end=history.total;
            if(!width && end>12) cursor=end-12;
            cursor=copyPending(history.ring,events,cursor,end);
        }
        while(cursor<end){
            printEntry(events[cursor++%64],width);
            width=0;
        }
        if(!width || now!=last){
            wchar_t line[192]{};
            int n=swprintf_s(line,L"  Центр %ls · %lu   + %u   − %u   повторов %u   потери %lu   код %lu",
                             now.active?L"Вкл":L"Выкл",now.presses,now.up,now.down,now.repeats,now.lost,now.error);
            consolePrint(L"%-*ls\r",width,line);
            width=n;
            last=now;
        }
        if(WaitForSingleObject(shutdownEvent,0)!=WAIT_TIMEOUT) break;
        if(key(100)==27) break;
    }
}
void edit(){
    const wchar_t* labels[]={L"Один клик",L"Два клика",L"Три клика",L"Удержание",L"Интервал кликов",
        L"Порог удержания",L"Антидребезг",L"Интервал опроса",L"Логирование",L"Громкость ± (микрофон)",
        L"Шаг громкости",L"Озвучивание кнопок",L"Значения по умолчанию",L"Назад"};
    constexpr int count=_countof(labels);
    int i=0;
    for(;;){
        auto revision=settingsRevision.load();
        auto c=settings();
        header(true);
        for(int j=0;j<count;j++){
            color(i==j?11:7);
            consolePrint(L"  %lc %-25ls",i==j?L'›':L' ',labels[j]);
            if(j<4) consolePrint(L"  %ls",actions[c.v[j]]);
            else if(j<8) consolePrint(L"  %d мс",c.v[j]);
            else if(j==11) consolePrint(L"  %ls",c.buttonSounds?L"Вкл":L"Выкл");
            else if(j==10) consolePrint(L"  %d%%",c.volumeStep);
            else if(j==9) consolePrint(L"  %ls",c.volume?L"Вкл":L"Выкл");
            else if(j==8) consolePrint(L"  %ls",c.logging?L"Вкл":L"Выкл");
            consolePrint(L"\n");
        }
        if(i==9 || c.volume){
            color(14);
            consolePrint(L"  При MUTE программа занимает вход и получает звук гарнитуры.\n"
                         L"  Без MUTE кнопки ± на паузе, пока другая программа пишет звук.\n");
        }
        color(8); consolePrint(L"\n  ↑↓ Выбор    ←→ Изменить    Enter Выбрать    Esc Назад\n  Изменения применяются сразу.\n");
        menuFrame.show();
        int k;
        do { k=key(200); } while(!k && revision==settingsRevision && WaitForSingleObject(shutdownEvent,0)==WAIT_TIMEOUT);
        if(WaitForSingleObject(shutdownEvent,0)!=WAIT_TIMEOUT || k==27 || (k==13 && i==count-1)) return;
        if(k==upKey){i=(i+count-1)%count;continue;}
        if(k==downKey){i=(i+1)%count;continue;}
        if(k!=leftKey && k!=rightKey && k!=13) continue;
        if(i==count-1 || (i==count-2 && k!=13)) continue;
        std::unique_lock lock(settingsGate);
        c=settings();
        if(i==count-2) c={};
        else c.adjust(i,k==leftKey?-1:1);
        auto rc=applySettings(c);
        lock.unlock();
        if(rc) pauseMenu(rc);
    }
}

bool confirmUninstall(){
    bool yes=false;
    for(;;){
        header(true);
        color(12);
        consolePrint(L"  Удалить программу для текущего пользователя?\n\n");
        color();
        consolePrint(L"  Слушатель остановится. Будут безвозвратно удалены\n"
                     L"  установленная копия EarPods Remote, автозапуск,\n"
                     L"  настройки, калибровка громкости и журналы.\n\n");
        color(yes?7:11);
        consolePrint(L"  %lc Нет, отменить\n",yes?L' ':L'›');
        color(yes?12:7);
        consolePrint(L"  %lc Да, удалить программу и данные\n",yes?L'›':L' ');
        color();
        consolePrint(L"\n  ↑↓ Выбор    Enter Подтвердить    Esc Отмена\n");
        menuFrame.show();
        int k=key();
        if(k==27) return false;
        if(k==13) return yes;
        if(k==upKey || k==downKey) yes=!yes;
    }
}
void uninstallProgram(Scheduler& tasks){
    PWSTR raw=nullptr;
    auto hr=SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&raw);
    wstring target=L"LocalAppData";
    Handle child;
    if(SUCCEEDED(hr)){
        wstring base=raw;
        CoTaskMemFree(raw);
        stopListening();
        hr=uninstall::clean(tasks,base,regPath,child,target);
    }
    if(FAILED(hr)){
        header();
        consolePrint(L"  Удаление не завершено. Проверьте %ls\n",target.c_str());
        pauseMenu(hr);
    }else SetEvent(shutdownEvent);
}
void menu(){
    Scheduler tasks;
    const wchar_t* items[]={L"Включить автозапуск",L"Отключить автозапуск",L"Запустить слушатель",
        L"Остановить слушатель",L"Перезапустить слушатель",L"Настройки",L"Мониторинг нажатий",
        L"Диагностика",L"Закрыть меню",L"Завершить программу",L"Удалить программу"};
    constexpr int count=_countof(items);
    int i=running?6:2;
    bool enabled=false;
    HRESULT hr=tasks.status(enabled);
    while(WaitForSingleObject(shutdownEvent,0)==WAIT_TIMEOUT){
        const auto volume=pods::status.load();
        header(true);
        const auto shown=showStatus(enabled,hr,volume);
        bool allowed[]={!enabled,enabled,!running,running,running,true,running,true,true,true,true};
        static_assert(_countof(allowed)==count);
        if(!allowed[i]) i=running?6:2;
        consolePrint(L"\n");
        for(int j=0;j<count;j++){
            color(!allowed[j]?8:i==j?11:7);
            consolePrint(L"  %lc %ls\n",j==i?L'›':L' ',items[j]);
        }
        color(7); consolePrint(L"\n  ↑↓ Выбор    Enter Выполнить    Esc Закрыть меню\n");

        menuFrame.show();
        // Only rebuild the frame when the displayed capture state changes or a key arrives.
        int k;
        do {
            k=key(running ? 75 : INFINITE);
            if(!k && running){
                const auto current=snapshot();
                if(current.active!=shown.active || current.error!=shown.error ||
                   current.lost!=shown.lost || current.mediaError!=shown.mediaError) break;
            }
        } while(!k && pods::status.load()==volume && WaitForSingleObject(shutdownEvent,0)==WAIT_TIMEOUT);
        if(k==27 || (k==13 && i==8)) return;
        if(k==upKey || k==downKey){
            do{i=(i+(k==upKey?count-1:1))%count;}while(!allowed[i]);
        }
        if(k!=13) continue;
        if(i==9){ SetEvent(shutdownEvent); return; }
        if(i==10){
            if(confirmUninstall()){
                uninstallProgram(tasks);
                hr=tasks.status(enabled);
            }
            continue;
        }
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
            header(); hr=tasks.status(enabled); showStatus(enabled,hr,pods::status.load());
            auto c=settings();
            consolePrint(L"\n  Интервал кликов %d мс, удержание %d мс, опрос %d мс\n",c.v[4],c.v[5],c.v[7]);
            consolePrint(L"  Удержание → %ls\n",actions[c.v[3]]);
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
void openMenu(bool monitorFirst){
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
            // The first ShowWindow can inherit SW_HIDE from the background launcher.
            ShowWindow(window,SW_SHOW);
            if(!IsWindowVisible(window) || IsIconic(window))
                ShowWindow(window,SW_RESTORE);
            SetForegroundWindow(window);
        }
        CONSOLE_CURSOR_INFO cursor{20,FALSE};
        SetConsoleCursorInfo(consoleOutput,&cursor);
        if(monitorFirst) monitor();
        if(WaitForSingleObject(shutdownEvent,0)==WAIT_TIMEOUT) menu();

        FreeConsole();
    }

    if(!running) SetEvent(shutdownEvent);
    CoUninitialize();
    SetEvent(menuDone);
}

int run(bool background,bool monitorFirst=false){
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
    startListening();
    std::jthread ui;
    HANDLE events[]={shutdownEvent,menuDone,showMenu};
    for(;;){
        DWORD rc=MsgWaitForMultipleObjects(3,events,FALSE,INFINITE,QS_ALLINPUT);
        if(rc==0 || rc==WAIT_FAILED) break;
        if(rc==1 && ui.joinable()) ui.join();
        if(rc==2){
            if(!ui.joinable()){
                ui=std::jthread(openMenu,monitorFirst);
                monitorFirst=false;
            }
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
    if(op==L"--monitor") return run(false,true);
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
        const auto cfg=settings();
        Codec codec;
        auto version=driver(&codec);
        bool acer=codec==Codec::acer255;
        printf("gapMs=%d holdMs=%d holdAction=%s ",
               cfg.v[4],cfg.v[5],actionName[cfg.v[3]]);
        printf("exeCommit=%s source=%s active=%d ",buildCommit,acer?"RtCOM":"ETW",s.active);
        printf("driver=%ls pending=%d autostart=%d taskError=%08lX PID=%lu mapped=%d ETW=%d error=%lu mediaError=%lu presses=%lu lost=%lu logging=%d volume=%d volumeStep=%d buttonSounds=%d\n",
            version.c_str(),pending(),enabled,(unsigned long)hr,s.pid,ok,!acer && s.active,s.error,s.mediaError,s.presses,s.lost,cfg.logging,cfg.volume,cfg.volumeStep,cfg.buttonSounds);
        if(pods::hardware(codec).file) printf("volumeProfile=%ls\n",pods::hardware(codec).file);
        if(ok && cfg.volume)
            printf("volumeReady=%d upSteps=%u downSteps=%u repeats=%u mode=%s\n",
                   s.volumeReady,s.volumeUp,s.volumeDown,s.repeats,pods::modeName(static_cast<pods::Status>(s.volumeMode)));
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
