#include "session_audio.h"
#include "trace.h"
#include "volume.h"
#include <cassert>
#include <cstdio>
#include <vector>
#include "uninstall.h"
#include <cassert>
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
    for(auto& path:{exe,dir/L"volume.bin",logs/L"media.log",logs/L"media.log.1",logs/L"keep.txt"})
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
    assert(clean()==E_ACCESSDENIED && fs::exists(exe) && fs::exists(dir/L"volume.bin"));
    tasks.result=HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    assert(clean()==S_OK && !child && !fs::exists(dir));
    assert(!fs::exists(logs/L"media.log") && !fs::exists(logs/L"media.log.1"));
    assert(fs::exists(logs/L"keep.txt") && fs::remove(logs/L"keep.txt"));
    assert(RegOpenKeyExW(HKEY_CURRENT_USER,registry.c_str(),0,KEY_READ,&key)==ERROR_FILE_NOT_FOUND);
    assert(clean()==S_OK && !fs::exists(logs));
    assert(fs::remove(base/L"Programs") && fs::remove(base));
    puts("Uninstall: task failure, missing task, registry, calibration, logs, foreign files and retry OK");
}

struct FakeVolume final : IChannelAudioVolume {
    float levels[2]{0.8f,0.3f};
    std::vector<float> history;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void**) override{return E_NOINTERFACE;}
    ULONG STDMETHODCALLTYPE AddRef() override{return 2;}
    ULONG STDMETHODCALLTYPE Release() override{return 1;}
    HRESULT STDMETHODCALLTYPE GetChannelCount(UINT* n) override{*n=2;return S_OK;}
    HRESULT STDMETHODCALLTYPE SetChannelVolume(UINT,float,LPCGUID) override{return E_FAIL;}
    HRESULT STDMETHODCALLTYPE GetChannelVolume(UINT,float*) override{return E_FAIL;}
    HRESULT STDMETHODCALLTYPE SetAllVolumes(UINT n,const float* v,LPCGUID) override{
        assert(n==2); std::copy_n(v,n,levels);history.push_back(v[0]);return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAllVolumes(UINT n,float* v) override{
        assert(n==2);std::copy_n(levels,n,v);return S_OK;
    }
};
int main(){
    testUninstall();
    FakeVolume fake;
    winrt::com_ptr<IChannelAudioVolume> volume;
    volume.copy_from(&fake);
    {
        SessionFade m;
        assert(!m.acquire({}));
        assert(m.acquire(volume) && fake.levels[0]==0 && fake.levels[1]==0);
        assert(fake.history.size()==15 && std::is_sorted(fake.history.rbegin(),fake.history.rend()));
        assert(m.release() && m.release());
        assert(fake.history.size()==25 && std::is_sorted(fake.history.begin()+15,fake.history.end()));
        assert(fake.levels[0]==0.8f && fake.levels[1]==0.3f);
        assert(m.acquire(volume));
        m.since=GetTickCount64()-2100;
        m.expire(); assert(!m && fake.levels[0]==0.8f);
        assert(m.acquire(volume));
        fake.levels[0]=0.5f; fake.levels[1]=0.25f;
        assert(m.release() && fake.levels[0]==0.5f && fake.levels[1]==0.25f);
        assert(m.acquire(volume));
    }
    assert(fake.levels[0]==0.5f && fake.levels[1]==0.25f);
    puts("Smooth fade: monotonic, balance, timeout, external change, cleanup OK");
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
    assert(playbackRing[0].fastPause);
    assert(history.total==1 && !history.ring[0].volume && history.ring[0].event.kind==Down);
    history.volume(1,false,false);
    history.volume(-1,true,true);
    assert(history.ring[1].volume==1 && !history.ring[1].repeat && !history.ring[1].sharedInput);
    assert(history.ring[2].volume==-1 && history.ring[2].repeat && history.ring[2].sharedInput);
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
    puts("Monitor: volume steps and repeats stay out of playback queue OK");
    payload[1]=0x0c000005;
    onEvent(&ev); assert(button.down<0);
    h.ProviderId=msg82;
    payload[1]=0x0400000d;
    onEvent(&ev); assert(state.presses==1);
    h.EventDescriptor.Id=53;
    onEvent(&ev); assert(state.presses==2);
    button.count=1;
    record(Down,0);
    assert(!playbackRing[(state.total-1)%64].fastPause);
    button.reset();
    button.cfg.v[0]=2;
    record(Down,0);
    assert(!playbackRing[(state.total-1)%64].fastPause);
    button.cfg=Settings{};
    puts("Synthetic WPP filters: 9882 / 9888 / malformed / unplug OK");
    Settings defaults;
    {
        bool mute=true, recording=false;
        int checks=0;
        auto mode=[&]{
            return pods::selectMode([&]{return mute;},[&]{++checks;return recording;});
        };
        assert(mode()==pods::Status::active && checks==0);
        mute=false;
        assert(mode()==pods::Status::shared);
        recording=true;
        assert(mode()==pods::Status::recording);
        recording=false;
        assert(mode()==pods::Status::shared);
        mute=true;
        assert(mode()==pods::Status::active && checks==3);
        puts("Volume modes: mute, unmute, pause for recording, resume, mute OK");
    }
    assert(defaults.valid() && defaults.logging==0 && defaults.volume==0);
    static_assert(offsetof(Settings,volume)==36);
    defaults.volume=1; assert(defaults.valid());
    defaults.volume=2; assert(!defaults.valid()); defaults.volume=0;
    {
        pods::Profile p{};
        assert(!p.valid());
        pods::FrontEnd input;
        pods::Training train(true);
        for(int i=0;i<48000;i++){
            int t=i%12000;
            float sample=(t>=2000 && t<2020)?-6000.f:(t>=8000 && t<8020)?6000.f:0.f;
            input.push(sample,[&](auto& e){train.add(e);});
        }
        assert(train.presses.size()==4 && train.releases.size()==4);
        assert(pods::learn(train.presses,p.up)==4);
        assert(pods::learn(train.releases,p.upRelease)==4);
        p.down=p.up; p.downRelease=p.upRelease;
        p.down.level/=25; p.downRelease.level/=25;
        assert(p.valid());
        // Compare the old classify path with the scores reused for logging.
        auto verifyScores=[&](auto original){
            auto cached=original;
            int t=0;
            for(float gain:{1.f,0.04f,0.02f,0.4f,0.f}){
                for(auto sample:{train.presses.front(),train.releases.front()}){
                    sample.time=t*pods::ms;
                    sample.peak*=gain;
                    const pods::EdgeScores scores(sample,p);
                    assert(original.classify(sample,p)==cached.classifyScores(sample,p,scores.on,scores.off));
                    assert(original.held==cached.held && original.weakDown==cached.weakDown);
                    for(int dt:{499,500,650})
                        assert(original.repeat((t+dt)*pods::ms)==cached.repeat((t+dt)*pods::ms));
                    t+=800;
                }
            }
        };
        verifyScores(pods::Detector{});
        verifyScores(pods::SharedDetector{});
        puts("Volume: reused scores match original MUTE and UNMUTE decisions OK");
        pods::Detector d;
        auto edge=train.presses.front();
        assert(d.classify(edge,p)==1);
        assert(d.classify(edge,p)==0);
        assert(d.classify(train.releases.front(),p)==0);
        assert(d.repeat(edge.time+600*pods::ms)==0);
        for(int percent=0;percent<=100;++percent)
            assert(pods::lowerVolumeStep(percent/100.f)==std::max(0,percent-2)/100.f);
        float outputLevel=0.58f;
        for(int percent=56;percent>=0;percent-=2){
            outputLevel=pods::lowerVolumeStep(outputLevel);
            assert(outputLevel==percent/100.f);
        }
        puts("Volume down: fixed 2 point steps, 58 to 0, odd levels and floor OK");
        assert(!pods::withinVolumeRange(1,1.f) && pods::withinVolumeRange(-1,1.f));
        assert(!pods::withinVolumeRange(-1,0.f) && pods::withinVolumeRange(1,0.f));
        for(int key:{1,-1}){
            assert(pods::withinVolumeRange(key,0.5f));
            pods::Detector hold;
            auto start=train.presses.front(),stop=train.releases.front();
            if(key<0){start.peak/=25;stop.peak/=25;}
            auto at=[&](int t){return start.time+t*pods::ms;};
            assert(hold.classify(start,p)==key);
            if(key<0){
                auto noise=start;
                noise.time=at(90); noise.peak=76; noise.wave.fill(0);
                assert(!hold.classify(noise,p));
            }
            assert(!hold.repeat(at(499)) && hold.repeat(at(500))==key);
            assert(!hold.repeat(at(649)) && hold.repeat(at(650))==key);
            stop.time=at(720);
            assert(!hold.classify(stop,p) && !hold.repeat(at(800)));
            hold={}; hold.classify(start,p);
            for(int i=0;i<50;i++) assert(hold.repeat(at(500+i*150))==key);
            stop.time=at(7950);
            assert(!hold.classify(stop,p) && !hold.repeat(at(8000)));
            hold={}; hold.classify(start,p);
            for(int i=0;i<64;i++) assert(hold.repeat(at(500+i*150))==key);
            assert(!hold.repeat(at(10100)));
            hold={}; hold.classify(start,p);
            assert(hold.repeat(at(900))==key && !hold.repeat(at(901)));
            assert(!hold.repeat(at(12000)));
            hold={}; hold.classify(start,p);
            stop.wave.fill(0); stop.time=at(80);
            assert(!hold.classify(stop,p) && !hold.repeat(at(500)));
        }
        puts("Volume hold: both directions, release, ambiguous edge, cap, no catch-up OK");
        edge.time+=12000;
        edge.peak/=25;
        assert(d.classify(edge,p)==-1);
        edge.time+=12000;
        edge.wave.fill(0);
        assert(d.classify(edge,p)==0);
        // A marginal minus must wait for a matching release and fire once.
        pods::Detector soft;
        auto pair=[&](float a,float b,int t,float level,float shift=0){
            pods::Edge e{};
            e.time=t*pods::ms;
            e.peak=level;
            e.shift=shift;
            e.wave[pods::lag]=a;
            e.wave[pods::lag+200]=b;
            return soft.classify(e,p);
        };
        p.down.wave.fill(0); p.down.wave[0]=-1;
        p.downRelease.wave.fill(0); p.downRelease.wave[0]=1;
        assert(pair(-0.8f,0.6f,10,-125)==0);
        assert(pair(1,0,120,76)==-1);
        assert(pair(1,0,160,76)==0);
        assert(pair(-0.8f,0.6f,500,-125)==0);
        assert(pair(1,0,810,76)==-1);
        assert(pair(-0.758f,0.652f,1100,-111)==0);
        assert(pair(0.635f,0.773f,1236,117)==-1);
        assert(pair(-0.84f,0.543f,1500,-129)==0);
        assert(pair(0.665f,0.747f,1631,-196,-6.40f)==-1);
        assert(pair(-0.8f,0.6f,1800,-125)==0);
        assert(pair(0.3f,0.95f,1920,105)==0);
        soft={};
        const float quiet=0.31f*p.down.level;
        assert(pair(-0.70f,0.714f,2000,-quiet)==0);
        assert(pair(1,0,2110,quiet)==-1);
        assert(!soft.repeat(2500*pods::ms));
        assert(pair(-0.70f,0.714f,2700,-quiet)==0);
        assert(!soft.repeat(3200*pods::ms));
        soft={};
        assert(pair(-0.80f,0.60f,3000,-quiet)==0);
        assert(!soft.repeat(3499*pods::ms));
        assert(soft.repeat(3500*pods::ms)==-1);
        assert(soft.repeat(3650*pods::ms)==-1);
        assert(!pair(1,0,3700,quiet));
        assert(!soft.repeat(4000*pods::ms));
        for(float level:{53.f,76.f,111.f,175.f,235.f}){
            soft={};
            assert(!pair(-0.80f,0.60f,100,-level));
            assert(!pair(0.25f,0.968f,220,40)); // background, not release
            assert(!soft.repeat(599*pods::ms));
            assert(soft.repeat(600*pods::ms)==-1);
            assert(!pair(1,0,690,level));
            assert(!soft.repeat(750*pods::ms));
            soft={};
            assert(!pair(-0.80f,0.60f,100,-level));
            assert(pair(1,0,420,level)==-1);
            assert(!soft.repeat(600*pods::ms));
        }
        soft={};
        assert(!pair(-0.80f,0.60f,100,-quiet));
        for(int i=0;i<50;i++) assert(soft.repeat((600+i*150)*pods::ms)==-1);
        assert(!pair(1,0,8050,quiet));
        assert(!soft.repeat(8100*pods::ms));
        // A release transient must never turn into an unbounded minus gesture.
        soft={};
        assert(!pair(-0.91f,0.415f,100,-quiet));
        assert(pair(1,0,177,quiet)==-1);
        assert(!pair(-0.694f,0.720f,209,-58));
        assert(!soft.repeat(709*pods::ms));
        assert(!soft.repeat(859*pods::ms));
        soft={};
        assert(soft.classify(train.presses.front(),p)==1);
        auto plusUp=train.releases.front();
        assert(!soft.classify(plusUp,p));
        int afterPlus=int(plusUp.time/pods::ms);
        assert(!pair(-0.826f,0.564f,afterPlus+62,-185));
        assert(!soft.repeat((afterPlus+562)*pods::ms));
        assert(!pair(-0.826f,0.564f,afterPlus+900,-185));
        assert(soft.repeat((afterPlus+1400)*pods::ms)==-1);
        puts("Volume: 32 ms and 62 ms release transients do not trigger minus repeats OK");
        for(auto delay:{235,328}){
            soft={};
            assert(soft.classify(train.presses.front(),p)==1);
            assert(!soft.classify(plusUp,p));
            int t=afterPlus+delay;
            if(delay==235) assert(!pair(-0.868f,0.497f,t,-1.318f*p.down.level));
            else assert(!pair(-0.677f,0.736f,t,-1.567f*p.down.level));
            assert(!soft.repeat((t+500)*pods::ms));
            assert(!soft.repeat((t+700)*pods::ms));
        }
        soft={};
        assert(pair(-1,0,100,-150)==-1);
        assert(!pair(0.729f,0.685f,362,15));
        assert(!soft.repeat(600*pods::ms));
        soft={};
        assert(!pair(-0.80f,0.60f,100,-107));
        assert(soft.repeat(600*pods::ms)==-1);
        assert(!pair(0.729f,0.685f,680,15));
        assert(!soft.repeat(750*pods::ms));
        puts("Volume: weak release and ambiguous minus after plus OK");
        soft={};
        assert(!pair(-0.829f,0.559f,100,-121));
        assert(!pair(-0.810f,0.586f,146,-41));
        assert(!pair(-0.722f,0.692f,367,-33));
        assert(!soft.repeat(600*pods::ms));
        assert(!soft.repeat(900*pods::ms));
        // Replay rounded peak and NCC values from the idle false positive.
        auto idleProfile=p;
        idleProfile.down.level=235.38f;
        idleProfile.up.level=6381.f;
        pods::Edge noisy{};
        noisy.time=2000*pods::ms;
        noisy.peak=-150;
        for(int i=0;i<pods::length;i++)
            noisy.wave[pods::lag+i]=600*p.down.wave[i]+35;
        assert(pods::coreMatch(noisy,p.down)>.99f);
        assert(pods::coreMatch(noisy,p.downRelease)<.5f);
        for(size_t i=0;i<noisy.wave.size();i++)
            noisy.wave[i]=static_cast<float>(100*std::sin(i*.1));
        assert(pods::coreMatch(noisy,p.down)==0);
        // Replay RAW peaks before software scaling, including both gain ranges.
        for(int key : {-1,1}){
            pods::SharedDetector raw;
            auto pulse=[&](int t,float peak,float on,float off){
                pods::Edge e{};
                e.time=t*pods::ms;
                e.peak=peak*pods::sharedRawScale;
                return raw.classifyScores(e,idleProfile,on,off);
            };
            auto press=[&](int t){
                return key>0 ? pulse(t,-5832,.928f,.172f) : pulse(t,-260,.882f,.190f);
            };
            auto release=[&](int t){
                return key>0 ? pulse(t,12032,.150f,.977f) : pulse(t,536,-.074f,.871f);
            };
            assert(press(100)==key);
            assert(!release(250));
            assert(!raw.repeat(600*pods::ms));
            assert(press(800)==key);
            assert(!raw.repeat(1299*pods::ms));
            assert(raw.repeat(1300*pods::ms)==key);
            assert(!raw.repeat(1449*pods::ms));
            assert(raw.repeat(1450*pods::ms)==key);
            assert(!release(1500));
            assert(!raw.repeat(1600*pods::ms));
            assert(pulse(2000,-17862,.951f,.199f)==1);
            assert(!pulse(2150,28826,.157f,.983f));
            assert(!raw.repeat(2500*pods::ms));
        }
        puts("UNMUTE RAW: both keys, taps, 500/150 ms repeats and releases OK");
        // UNMUTE 00:21:44.650: release at 1120 ms was discarded as
        // too loud, allowing five more steps down to zero.
        {
            pods::SharedDetector raw;
            auto edgeAt=[&](int t,float peak,float on,float off){
                pods::Edge e{};
                e.time=t*pods::ms;
                e.peak=peak;
                return raw.classifyScores(e,idleProfile,on,off);
            };
            assert(edgeAt(0,-148,.875f,.158f)==-1);
            for(int t:{500,655,810,965}) assert(raw.repeat(t*pods::ms)==-1);
            assert(!edgeAt(1120,745,.223f,.593f));
            assert(!raw.held && !raw.remaining);
            for(int t=1120;t<2000;t+=150) assert(!raw.repeat(t*pods::ms));
            assert(!edgeAt(2000,-148,.820f,.158f));
            assert(raw.softHold);
            assert(!edgeAt(2410,745,.223f,.593f));
            assert(!raw.softHold && raw.weakDown<0 && !raw.repeat(2500*pods::ms));
            assert(!edgeAt(2650,745,.223f,.593f));
            assert(edgeAt(2800,-148,.875f,.158f)==-1);
            assert(!edgeAt(2950,224,.249f,.854f));
            assert(!raw.repeat(3300*pods::ms));
        }
        puts("UNMUTE: oversized release cancels pending and active minus repeats OK");
        pods::Detector idle;
        auto logged=[&](int t,float peak,float on,float off){
            pods::Edge e{};
            e.time=t*pods::ms;
            e.peak=peak;
            assert(!idle.classifyScores(e,idleProfile,on,off));
        };
        logged(296,-85,.677f,.397f);
        logged(452,-46,.889f,-.464f);
        logged(561,28,-.310f,.639f);
        logged(669,-68,.760f,-.224f);
        logged(683,98,.302f,.639f);
        assert(!idle.repeat(1169*pods::ms) && !idle.repeat(1320*pods::ms));
        logged(2000,-68,.810f,-.224f);
        assert(idle.softHold);
        logged(2014,98,.302f,.639f);
        assert(!idle.repeat(2500*pods::ms));
        puts("Volume: idle sequence and 14 ms transient produce no steps OK");
        // Replay missed MUTE presses. Both need a clear release and must
        // never start repeating just because the microphone went quiet.
        auto mutedPair=[&](float peak,float on,float off,int duration,float end,float endOn,float endOff){
            idle={};
            logged(0,peak,on,off);
            assert(!idle.repeat(500*pods::ms));
            pods::Edge e{};
            e.time=duration*pods::ms;
            e.peak=end;
            assert(idle.classifyScores(e,idleProfile,endOn,endOff)==-1);
            assert(!idle.repeat(e.time+500*pods::ms));
        };
        mutedPair(-65,.700f,.364f,3851,46,.366f,.770f);
        mutedPair(-50,.593f,-.154f,1445,58,.315f,.652f);
        mutedPair(-67,.676f,.337f,4631,95,-.062f,.781f);
        puts("MUTE: marginal presses confirmed on release only OK");
        // Replay the two missed minus holds using the logged press/release scores.
        auto replayHold=[&](float peak,float on,float off,int duration,float releasePeak,
                            float releaseOn,float releaseOff){
            idle={};
            logged(0,peak,on,off);
            assert(!idle.repeat(499*pods::ms));
            for(int t=500;t<duration;t+=150)
                assert(idle.repeat(t*pods::ms)==-1);
            logged(duration,releasePeak,releaseOn,releaseOff);
            assert(!idle.repeat((duration+200)*pods::ms));
        };
        replayHold(-57,.725f,.096f,4999,137,-.078f,.860f);
        replayHold(-70,.769f,.119f,2694,174,-.239f,.522f);
        idle={};
        logged(0,-68,.760f,-.224f);
        assert(!idle.repeat(500*pods::ms));
        idle={};
        logged(0,-70,.769f,.37f);
        assert(!idle.repeat(500*pods::ms));
        puts("Volume: both quiet holds repeat until release, ambiguous peaks rejected OK");
        p.up.wave[0]=NAN;
        assert(!p.valid());
        puts("Volume: disabled by default, calibration, NCC, release, invalid profile OK");
    }
    defaults.logging=1; assert(defaults.valid());
    defaults.logging=2; assert(!defaults.valid());
    Button b;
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
