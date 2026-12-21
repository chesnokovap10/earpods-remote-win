#include "trace.h"
#include <cassert>
#include <cstdio>
#include <vector>
#include "uninstall.h"
#include <filesystem>
#include <fstream>

namespace fs=std::filesystem;
struct TestTasks {
    HRESULT result=E_ACCESSDENIED;
    HRESULT configure(bool enable){ assert(!enable); return result; }
};

void testUninstall(){
    auto id=L"EarPodsRemote-test-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    auto base=fs::temp_directory_path()/id;
    auto dir=base/L"Programs"/L"EarPodsRemote", logs=base/L"EarPodsRemote";
    auto exe=dir/L"EarPodsRemote.exe";
    assert(fs::create_directory(base));
    assert(fs::create_directories(dir) && fs::create_directory(logs));
    for(auto& path:{exe,logs/L"media.log",logs/L"media.log.1",logs/L"keep.txt"})
        assert(std::ofstream(path).put('x'));
    auto registry=L"Software\\"+id;
    HKEY key;
    DWORD disposition=0;
    assert(!RegCreateKeyExW(HKEY_CURRENT_USER,registry.c_str(),0,nullptr,0,KEY_WRITE,nullptr,&key,&disposition));
    assert(disposition==REG_CREATED_NEW_KEY);
    RegCloseKey(key);
    Handle child;
    TestTasks tasks;
    wstring target;
    auto clean=[&]{return uninstall::clean(tasks,base.native(),registry.c_str(),child,target);};
    assert(clean()==E_ACCESSDENIED && fs::exists(exe));
    tasks.result=HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    assert(clean()==S_OK && !child && !fs::exists(dir));
    assert(!fs::exists(logs/L"media.log") && !fs::exists(logs/L"media.log.1"));
    assert(fs::exists(logs/L"keep.txt") && fs::remove(logs/L"keep.txt"));
    assert(RegOpenKeyExW(HKEY_CURRENT_USER,registry.c_str(),0,KEY_READ,&key)==ERROR_FILE_NOT_FOUND);
    assert(clean()==S_OK && !fs::exists(logs));
    assert(fs::remove(base/L"Programs") && fs::remove(base));
    puts("Uninstall: task failure, missing task, registry, logs, foreign files and retry OK");
}

int main(){
    {
        auto asus=identifyCodec(L"HDAUDIO\\FUNC_01&VEN_10EC&DEV_0294&SUBSYS_104318D3");
        auto acer=identifyCodec(L"HDAUDIO\\FUNC_01&VEN_10EC&DEV_0255&SUBSYS_10251434&REV_1000");
        assert(asus==Codec::alc294 && acer==Codec::acer255);
        assert(identifyCodec(L"VEN_10EC&DEV_0255&SUBSYS_10251435")==Codec::unknown);
        assert(knownDriver(acer,L"6.0.9003.1"));
        assert(!knownDriver(asus,L"6.0.9003.1"));
        assert(knownDriver(asus,L"6.0.9882.1"));
        assert(knownDriver(asus,L"6.0.9888.1"));
        assert(!knownDriver(acer,L"6.0.9888.1"));
    }
    {
        struct FakeCodec {
            DWORD index=0x1c;
            bool fail=false;
            DWORD get(DWORD node,DWORD verb,DWORD arg=0){
                assert(node==0x20);
                if(verb==13) return index;
                if(verb==5){index=arg;return 0;}
                assert(verb==12 && index==0x46);
                if(fail) throw 1;
                return 0x74;
            }
        } hw;
        assert(readHeadset(hw)==0x74 && hw.index==0x1c);
        hw.fail=true;
        try{readHeadset(hw);assert(false);}catch(int){assert(hw.index==0x1c);}
        AcerButton a;
        using enum AcerButton::Edge;
        assert(a.sample(true,4,0)==none && !a.ready);
        assert(a.sample(true,0x74,10000)==none);
        assert(a.sample(true,0x74,260000)==none && a.ready);
        assert(a.sample(true,4,300000)==press);
        assert(a.sample(true,4,320000)==none);
        assert(a.sample(true,0x74,437000)==release);
        assert(a.sample(true,4,510000)==press);
        assert(a.sample(false,4,520000)==cancel && !a.ready);
        assert(a.sample(true,0x74,530000)==none);
        assert(a.sample(true,0x74,780000)==none && a.ready);
        assert(a.sample(true,0xffff,790000)==cancel);
        assert(a.sample(true,0x74,800000)==none);
        assert(a.sample(true,0x74,1050000)==none);
        assert(a.sample(true,4,1450000)==cancel);
        puts("ALC255: selector restore, plug, press, release, disconnect and stall OK");
    }
    testUninstall();
    LARGE_INTEGER rate; QueryPerformanceFrequency(&rate); freq=rate.QuadPart;
    EVENT_RECORD ev{};
    unsigned payload[2]={32,0x0400000d};
    ev.UserData=payload;
    ev.UserDataLength=sizeof payload;
    auto& h=ev.EventHeader;
    h.TimeStamp.QuadPart=qpc();
    h.ProviderId=msg88;
    h.EventDescriptor.Id=53;
    onEvent(&ev); assert(state.total==0);
    h.EventDescriptor.Id=54;
    ev.UserDataLength=7;
    onEvent(&ev); assert(state.total==0);
    ev.UserDataLength=sizeof payload;
    onEvent(&ev); assert(state.presses==1);
    assert(playbackRing[0].kind==Down);
    assert(state.total==1 && state.presses==1);
    {
        int ring[4]={4,5,2,3}, out[4]={-1,-1,-1,-1};
        assert(copyPending(ring,out,6,6)==6);
        for(int x:out) assert(x==-1);
        assert(copyPending(ring,out,3,6)==3);
        assert(out[3]==3 && out[0]==4 && out[1]==5 && out[2]==-1);
        assert(copyPending(ring,out,0,6)==2 && out[2]==2);
        printf("History: idle, wrap, overflow OK. Status %zu bytes, queue %zu bytes\n",
               sizeof(State),sizeof(playbackRing));
    }
    payload[1]=0x0c000005;
    onEvent(&ev); assert(button.down<0);
    h.ProviderId=msg82;
    payload[1]=0x0400000d;
    onEvent(&ev); assert(state.presses==1);
    h.EventDescriptor.Id=53;
    onEvent(&ev); assert(state.presses==2);
    puts("Synthetic WPP filters: 9882 / 9888 / malformed / unplug OK");
    Settings defaults;
    defaults.logging=1; assert(defaults.valid());
    defaults.logging=2; assert(!defaults.valid());
    {
        Settings c;
        assert(c.v[4]==800 && c.v[5]==4000 && c.v[3]==0 && !c.logging);
        c.adjust(3,-1); assert(c.v[3]==4);
        c.adjust(3,1); assert(c.v[3]==0);
        c.v[3]=5; assert(!c.valid());
        int legacy[]={2,1,3,5,350,600,20,5,1,1,5};
        for(DWORD bytes:{40u,44u}){
            auto saved=decodeSettings(legacy,bytes);
            assert(saved.v[0]==2 && saved.v[3]==0 && saved.v[4]==350 && saved.logging==1);
        }
        legacy[3]=4;
        for(DWORD bytes:{32u,36u,40u,44u}){
            auto saved=decodeSettings(legacy,bytes);
            assert(saved.v[3]==4 && saved.logging==(bytes>=36));
        }
        assert(decodeSettings(legacy,35).v[0]==1);
        Button sampleButton;
        std::vector<Kind> events;
        auto log=[&](Kind kind,int){events.push_back(kind);};
        sampleButton.input(0,true,log);
        sampleButton.advance(3999999,log); assert(events.size()==1);
        sampleButton.advance(4000000,log); assert(events.size()==1);
        sampleButton.advance(4500000,log); sampleButton.input(5000000,false,log);
        sampleButton.advance(6000000,log);
        assert((events==std::vector<Kind>{Down,Up,Hold}));
        events.clear(); sampleButton.reset();
        sampleButton.input(0,true,log); sampleButton.input(100000,false,log);
        sampleButton.advance(799999,log); assert(events.size()==2);
        sampleButton.advance(800000,log); assert(events.back()==Single);
        puts("Settings migration, 800 ms click and hold on release OK");
    }
    Button b;
    // The historical replay was recorded with the original 300/600 ms settings.
    b.cfg.v[3]=0; b.cfg.v[4]=300; b.cfg.v[5]=600;
    std::vector<Kind> result;
    int n=0,u=0;
    auto emit=[&](Kind k,int ms){
        if(k==Down) ++n;
        else if(k==Up) { if(u==5) assert(ms==1728); ++u; }
        else result.push_back(k);
    };
    FILE* fp=nullptr;
    assert(!fopen_s(&fp,"tests/presses.txt","r"));
    char line[256],type[16]; double t;
    while(fgets(line,sizeof line,fp))
        if(sscanf_s(line,"%lf %15s",&t,type,16u)==2)
            b.input(int64_t(t*1000+.5),type[0]=='D',emit);
    fclose(fp);
    b.advance(7000000,emit);
    assert(n==11 && u==11);
    assert((result==std::vector<Kind>{Single,Triple,Single,Hold,Triple,Single,Single}));
    puts("Replay: 11 DOWN / 11 UP, two triples, hold, 341 ms gap separated");
    auto key=[&](int ms,bool d){ b.input(ms*1000LL,d,emit); };
    auto fresh=[&]{result.clear(); b.reset();};
    fresh();
    key(0,true); assert(result.empty());
    key(20,true); key(100,false); key(101,false); key(110,true); key(111,false);
    b.advance(299999,emit); assert(result.empty());
    b.advance(300000,emit); assert((result==std::vector<Kind>{Single}));
    fresh();
    key(0,true); key(150,false); key(299,true); key(400,false);
    b.advance(598999,emit); assert(result.empty());
    b.advance(599000,emit); assert((result==std::vector<Kind>{Double}));
    fresh();
    key(0,true); key(100,false); key(290,true); key(380,false); key(580,true);
    assert((result==std::vector<Kind>{Triple}));
    key(680,false); b.advance(1000000,emit); assert(result.size()==1);
    fresh();
    key(0,true); key(150,false); key(300,true); assert((result==std::vector<Kind>{Single}));
    b.advance(10400000,emit); assert(result.back()==Reset);
    fresh();
    key(0,true); key(100,false); key(200,true); b.reset(); b.advance(600000,emit);
    assert(result.empty());
    fresh(); key(0,true); b.advance(500000,emit); assert(result.empty());
    key(600,false); assert(result==std::vector<Kind>{Hold});
    fresh(); b.cfg.v[4]=800; key(0,true); key(650,false);
    assert((result==std::vector<Kind>{Hold}));
    fresh(); b.cfg.v[4]=300; b.cfg.v[0]=2;
    key(0,true); assert(result.empty()); key(100,false); b.advance(300000,emit);
    assert(result==std::vector<Kind>{Single});
    puts("Deferred single, 299/300 ms boundary, double timeout, instant triple, bounce, reset OK");
}
