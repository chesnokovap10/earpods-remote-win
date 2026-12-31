#include "playback.h"
#include "volume.h"
#include "trace.h"
#include "tones.h"
#include "profiles.h"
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
    pods::Profile asus{},acer{};
    assert(!pods::loadProfile(dir.native(),Codec::unknown,asus));
    assert(pods::loadProfile(dir.native(),Codec::alc294,asus));
    assert(pods::loadProfile(dir.native(),Codec::acer255,acer));
    assert(asus.valid() && acer.valid() && asus.minus.weakPairRelease==.80f);
    assert(fs::exists(dir/L"volume-ALC294.bin") && fs::exists(dir/L"volume-ALC255.bin"));
    assert(std::ofstream(dir/L"volume-ALC255.bin").put('x'));
    assert(!pods::loadProfile(dir.native(),Codec::acer255,acer));
    assert(pods::loadProfile(dir.native(),Codec::alc294,asus));
    assert(fs::remove(dir/L"volume-ALC294.bin"));
    asus.minus.weakPairRelease=.77f;
    assert(std::ofstream(dir/L"volume.bin",std::ios::binary).write(reinterpret_cast<const char*>(&asus),sizeof asus));
    assert(pods::loadProfile(dir.native(),Codec::alc294,asus) && asus.minus.weakPairRelease==.77f);
    assert(fs::remove(dir/L"volume-ALC255.bin"));
    assert(pods::loadProfile(dir.native(),Codec::acer255,acer) && acer.minus.weakPairRelease==.80f);
    puts("Codec profiles: embedded seeds, separate local files, migration, corruption OK");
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
    assert(clean()==E_ACCESSDENIED && fs::exists(exe) && fs::exists(dir/L"volume.bin"));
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
        using enum MediaStatus;
        for(auto kind:{Double,Triple}){
            assert(!startAfterSkip(kind,Paused,Paused,false));
            assert(startAfterSkip(kind,Paused,Closed,true));
            assert(startAfterSkip(kind,Stopped,Closed,true));
            assert(!startAfterSkip(kind,Playing,Closed,true));
            assert(!startAfterSkip(kind,Changing,Closed,true));
            assert(!startAfterSkip(kind,Paused,Playing,true));
            assert(startAfterSkip(kind,Playing,Paused,true));
        }
        assert(!startAfterSkip(Single,Paused,Closed,true));
        assert(!startAfterSkip(Hold,Stopped,Closed,true));
        TrackPanel panel;
        assert(!panel.ready(Paused,100));
        panel.start=true;
        assert(!panel.ready(Stopped,200));
        assert(!panel.ready(Changing,350));
        assert(!panel.ready(Paused,400));
        assert(panel.ready(Paused,550));
        assert(!panel.ready(Playing,600));
        panel.gap=true;
        assert(!panel.ready(Playing,700));
        assert(panel.ready(Playing,850));
        puts("Double/triple skip playback and session transitions OK");
    }
    for(int step=1;step<=Settings::maxVolumeStep;++step){
        float before=step/100.f;
        float target=pods::steppedVolume(before,-1,step);
        assert(pods::needsLowCue(before,target,true,false));
        assert(!pods::needsLowCue(before,target,true,true));
        assert(!pods::needsLowCue(before,target,false,false));
        assert(!pods::needsLowCue(0.f,0.f,true,false));
        assert(!pods::withinVolumeRange(-1,0.f));
    }
    puts("Zero: one cue on arrival, no cue or key at zero OK");
    using pods::Cue;
    for(auto cue:{Cue::step,Cue::low,Cue::high,Cue::enabled,Cue::disabled}){
        auto &tone=pods::waveform(cue);
        assert(tone.header.bytes<=sizeof tone.samples && tone.header.size==tone.header.bytes+36);
        assert(tone.samples[0]==0 && tone.samples[tone.header.bytes/2-1]==0);
        auto peak=*std::max_element(tone.samples.begin(),tone.samples.end());
        if(cue==Cue::enabled || cue==Cue::disabled){
            assert(tone.header.bytes==(cue==Cue::enabled?300u:100u)*48);
            assert(peak>21500 && peak<=25500);
        } else if(cue==Cue::low) assert(peak>22000 && peak<=26000);
        else assert(peak>11500 && peak<=13500);
    }
    assert(pods::waveform(Cue::step).header.bytes==84*48);
    assert(pods::waveform(Cue::low).header.bytes==156*48);
    assert(pods::waveform(Cue::enabled).samples!=pods::waveform(Cue::disabled).samples);
    assert(pods::waveform(Cue::low).samples!=pods::waveform(Cue::high).samples);
    puts("PCM cues: lengths, envelopes and distinct signals OK");
    {
        struct RouteIO {
            unsigned stream=0, pin=0x19, amp=0x80023f17;
            unsigned left=0x80, right=0x80;
            unsigned get(unsigned node,unsigned verb,unsigned arg=0) const {
                if(node==8 || node==9){
                    if(verb==0xf00) return arg==9?0x10051b:amp;
                    if(verb==0xf06) return stream;
                    if(verb==0xf02) return node==8?0x23:0x22;
                    if(verb==11) return arg==0x2000?left:right;
                }
                if(node==0x22 || node==0x23){
                    if(verb==0xf00) return 4;
                    if(verb==0xf01) return 0;
                    if(verb==0xf02) return pin;
                }
                return 0x24;
            }
        } hw;
        assert(pods::canUseAdc(hw,8) && !pods::activeMicRoute(hw,8).adc);
        hw.left=0x97;
        assert(!pods::canUseAdc(hw,8));
        hw.right=0x97;
        assert(pods::canUseAdc(hw,8)==0x97);
        for(unsigned invalid:{0x17u,0x25u,0xc0u,0xffffffffu}){
            hw.left=hw.right=invalid;
            assert(!pods::canUseAdc(hw,8));
        }
        hw.left=hw.right=0x97;
        puts("WaveRT: replug 97/97 accepted, unmuted and invalid gains rejected OK");
        hw.stream=0x10;
        assert(!pods::canUseAdc(hw,8));
        assert((pods::activeMicRoute(hw,8)==pods::MicRoute{8,0x23,0x19}));
        hw.pin=0x18;
        assert((pods::activeMicRoute(hw,9)==pods::MicRoute{9,0x22,0x18}));
        hw.pin=0x12; assert(!pods::activeMicRoute(hw,8).adc);
        hw.stream=0; hw.amp=0; assert(!pods::canUseAdc(hw,9));
        puts("WaveRT: idle ADC, mute capability, external route and array exclusion OK");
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
    payload[1]=0x0c000005;
    onEvent(&ev); assert(button.down<0);
    h.ProviderId=msg82;
    payload[1]=0x0400000d;
    onEvent(&ev); assert(state.presses==1);
    h.EventDescriptor.Id=53;
    onEvent(&ev); assert(state.presses==2);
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
        assert(pods::Detector{}.trigger()==30.f);
        verifyScores(pods::Detector{});
        puts("Volume: reused scores match direct classification OK");
        pods::Detector d;
        auto edge=train.presses.front();
        assert(d.classify(edge,p)==1);
        assert(d.classify(edge,p)==0);
        assert(d.classify(train.releases.front(),p)==0);
        assert(d.repeat(edge.time+600*pods::ms)==0);
        for(int percent=0;percent<=100;++percent)
            for(int step=1;step<=Settings::maxVolumeStep;++step)
                for(int direction:{-1,1})
                    assert(pods::steppedVolume(percent/100.f,direction,step)==
                           std::clamp(percent+direction*step,0,100)/100.f);
        using pods::KeyResult;
        for(int key:{-1,1}){
            auto target=pods::steppedVolume(.50f,key,5);
            auto system=pods::steppedVolume(.50f,key,2);
            assert(pods::keyResult(key,.50f,.50f,target,false)==KeyResult::waiting);
            assert(pods::keyResult(key,.50f,system,target,false)==KeyResult::adjust);
            assert(pods::keyResult(key,.50f,target,target,false)==KeyResult::complete);
            assert(pods::keyResult(key,.50f,system,target,true)==KeyResult::cancel);
            assert(pods::keyResult(-key,.50f,system,target,false)==KeyResult::cancel);
        }
        puts("Volume flyout: delayed key, correction, exact step, timeout and opposite movement OK");
        assert(pods::steppedVolume(.52f,-1,Settings{}.volumeStep)==.47f);
        puts("Volume steps: both directions, 1-10 points, floor and ceiling OK");
        assert(!pods::withinVolumeRange(1,1.f) && pods::withinVolumeRange(-1,1.f));
        assert(!pods::withinVolumeRange(-1,0.f) && pods::withinVolumeRange(1,0.f));
        for(int key:{1,-1}){
            assert(pods::withinVolumeRange(key,0.5f));
            pods::Detector hold;
            auto start=train.presses.front(),stop=train.releases.front();
            if(key<0){start.peak/=25;stop.peak/=25;}
            auto at=[&](int t){return start.time+t*pods::ms;};
            assert(hold.classify(start,p)==key);
            if(key>0){
                for(int arrival:{0,500}){
                    auto held=hold;
                    pods::LimitFeedback limit;
                    if(arrival) assert(held.repeat(at(arrival))==1);
                    assert(limit.reached(1,1.f,true,held.remaining));
                    int cues=1;
                    for(int t=arrival?650:500;t<=950;t+=150){
                        assert(!held.repeat(at(t-1)));
                        assert(held.repeat(at(t))==1 && limit.virtualStep(1,true));
                        if(limit.reached(1,1.f,true,held.remaining)) ++cues;
                    }
                    assert(cues==(arrival?4:5));
                    auto release=stop; release.time=at(1000);
                    assert(!held.classify(release,p) && !held.repeat(at(1100)));
                    assert(!limit.virtualStep(1,false));
                }
                pods::LimitFeedback limit;
                int left=10;
                assert(limit.reached(1,1.f,true,left) && limit.virtualStep(1,true));
                assert(!limit.reached(1,.95f,true,left) && !left);
                left=10;
                assert(!limit.reached(1,1.f,false,left) && !left);
                left=10;
                assert(!limit.reached(-1,0.f,true,left) && !left);
                puts("Maximum: virtual tones on arrival and held plus, release and external change OK");
            }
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
            pods::Detector raw;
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
            pods::Detector raw;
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
        idle={};
        logged(0,-62,.884f,.162f);
        assert(idle.softHold);
        logged(343,-35,.622f,.034f);
        logged(389,-16,.533f,.165f);
        for(int t=500;t<=2150;t+=150) assert(!idle.repeat(t*pods::ms));
        puts("MUTE: recorded 55 to 0 false repeat blocked OK");
        auto v1=idleProfile;
        idleProfile.version=0x45505202;
        idleProfile.minus={.90f,.80f,.28f};
        auto readBack=[&](const pods::Profile& value,size_t bytes,bool valid){
            FILE* file=nullptr;
            assert(!tmpfile_s(&file));
            assert(fwrite(&value,1,bytes,file)==bytes);
            rewind(file);
            pods::Profile loaded{};
            assert(pods::readProfile(file,loaded)==valid);
            if(valid) assert(loaded.minus.immediateScore==value.minus.immediateScore);
            fclose(file);
        };
        readBack(v1,9252,true);
        readBack(idleProfile,9264,true);
        readBack(idleProfile,sizeof idleProfile,false);
        assert(pods::embeddedProfile(Codec::alc294,idleProfile));
        readBack(idleProfile,sizeof idleProfile,true);
        readBack(idleProfile,9264,false);
        readBack(idleProfile,9252,false);
        auto invalid=idleProfile;
        invalid.minus.weakPairRelease=NAN;
        readBack(invalid,sizeof invalid,false);
        idle={};
        logged(0,-162,.722f,-.092f);
        logged(31,-122,.877f,-.115f);
        logged(45,41,-.116f,.646f);
        assert(!idle.repeat(550*pods::ms));
        idle={};
        logged(0,-115,.686f,.103f);
        logged(30,66,-.008f,.567f);
        logged(249,72,.261f,.691f);
        assert(!idle.repeat(500*pods::ms));
        idle={};
        logged(0,-75,.831f,.357f);
        logged(31,-83,.521f,.608f);
        logged(94,58,.180f,.471f);
        assert(!idle.repeat(500*pods::ms));
        puts("Volume profiles: legacy, calibrated, invalid and 58/54/60 false minus cases OK");
        idle={};
        logged(0,-62,.884f,.162f);
        assert(!idle.softHold && !idle.repeat(500*pods::ms));
        idle={};
        pods::Edge strong{};
        strong.peak=-120;
        assert(idle.classifyScores(strong,idleProfile,.963f,-.035f)==-1);
        for(auto codec:{Codec::alc294,Codec::acer255}){
        assert(pods::embeddedProfile(codec,idleProfile));
            idle={};
            logged(0,-79,.712f,.100f);
            logged(76,39,-.014f,.769f);
            logged(109,-49,.926f,-.209f);
            logged(251,49,-.107f,.783f);
            assert(!idle.repeat(700*pods::ms));
            idle={};
            logged(0,-69,.684f,.215f);
            logged(62,-127,.606f,.168f);
            logged(108,-147,.797f,-.013f);
            logged(125,-150,.540f,.272f);
            logged(156,-221,.608f,.137f);
            logged(171,-146,.752f,.063f);
            logged(190,67,-.059f,.618f);
            assert(!idle.repeat(700*pods::ms));
            puts("Calibration: false minus pairs at 20:23 and 20:24 rejected OK");
            idle={};
            logged(0,-88,.640f,-.056f);
            logged(63,-105,.595f,-.035f);
            logged(93,-43,.583f,-.022f);
            logged(124,-73,.545f,.048f);
            logged(156,-46,.532f,-.017f);
            logged(186,-37,.561f,-.109f);
            logged(218,-49,.509f,-.129f);
            logged(311,-36,.556f,-.143f);
            logged(872,64,.027f,.714f);
            assert(!idle.repeat(1000*pods::ms));
            puts("Calibration: 20:25 noisy late release rejected OK");
            idle={};
            logged(0,-50,.672f,.056f);
            logged(16,-18,.146f,.686f);
            logged(295,24,-.349f,.491f);
            logged(747,42,-.349f,.749f);
            assert(!idle.repeat(1000*pods::ms));
            puts("Calibration: 20:27 faint late release rejected OK");
            // MUTE 20:43:46: four taps, then one unconfirmed onset caused five repeats.
            idle={};
            auto pulse=[&](int t,float peak,float on,float off){
                pods::Edge e{};
                e.time=t*pods::ms;
                e.peak=peak;
                return idle.classifyScores(e,idleProfile,on,off);
            };
            assert(pulse(0,-217,.990f,-.077f)==-1);
            logged(184,159,.166f,.880f);
            logged(400,-121,.845f,.089f);
            assert(pulse(510,133,.111f,.880f)==-1);
            logged(1203,-100,.843f,.018f);
            assert(pulse(1298,111,.021f,.933f)==-1);
            logged(1619,-115,.747f,.097f);
            assert(pulse(1729,131,-.004f,.943f)==-1);
            logged(2205,56,-.399f,.814f);
            logged(2898,-146,.732f,-.068f);
            for(int t=500;t<=1550;t+=150) assert(!idle.repeat((2898+t)*pods::ms));
            puts("MUTE 20:43: four minus taps preserved, no runaway repeats OK");
        }
        assert(pods::embeddedProfile(Codec::alc294,idleProfile));
        // MUTE 20:14:52: a weak release in a burst confirmed a false click.
        idle={};
        logged(0,-72,.778f,-.028f);
        logged(15,-54,.690f,.130f);
        logged(30,-75,.667f,.154f);
        logged(237,49,.117f,.543f);
        logged(265,62,-.004f,.531f);
        logged(281,64,-.162f,.631f);
        assert(!idle.repeat(500*pods::ms));
        // MUTE 20:14:57: a single unconfirmed pulse drove nine repeats.
        idle={};
        logged(0,-54,.843f,.131f);
        for(int t=500;t<=2000;t+=150) assert(!idle.repeat(t*pods::ms));
        puts("MUTE: 50 to 45 false click and 45 to 0 isolated pulse rejected OK");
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
        mutedPair(-54,.843f,.131f,570,64,-.1f,.84f);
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
    {
        Settings c;
        const int expected[]={toggleVolume,2,3,0,800,3000,20,5,0,0,5,1};
        static_assert(sizeof expected==sizeof c);
        assert(!memcmp(&c,expected,sizeof c));
        Button factory;
        std::vector<int> dispatched;
        auto dispatchDefault=[&](Kind kind,int held){
            int action=factory.actionFor(kind,held);
            if(action) dispatched.push_back(action);
        };
        for(int clicks=1;clicks<=3;++clicks){
            factory.reset();
            for(int i=0;i<clicks;++i){
                factory.input(i*200000,true,dispatchDefault);
                factory.input(i*200000+90000,false,dispatchDefault);
            }
            factory.advance(1500000,dispatchDefault);
        }
        factory.reset();
        factory.input(0,true,dispatchDefault);
        factory.input(3000000,false,dispatchDefault);
        factory.advance(4000000,dispatchDefault);
        assert((dispatched==std::vector<int>{toggleVolume,2,3}));
        puts("Factory settings: volume toggle, next, previous, no hold action OK");
        static_assert(offsetof(Settings,volumeStep)==40);
        assert(c.volumeStep==5);
        c.adjust(10,1); assert(c.volumeStep==6);
        c.volumeStep=1; c.adjust(10,-1); assert(c.volumeStep==10);
        c.adjust(10,1); assert(c.volumeStep==1);
        c.adjust(9,1); assert(c.volume==1);
        c.adjust(9,-1); assert(c.volume==0);
        c.adjust(3,-1); assert(c.v[3]==toggleVolume);
        c.adjust(3,-1); assert(c.v[3]==4);
        c.adjust(3,1); assert(c.v[3]==toggleVolume);
        c.adjust(11,1); assert(!c.buttonSounds);
        c.adjust(3,1); assert(c.v[3]==0);
        int data[12]; memcpy(data,&c,sizeof c);
        auto off=decodeSettings(data,sizeof data); assert(!off.buttonSounds && !off.v[3]);
        assert(decodeSettings(data,40).v[3]==toggleVolume);
        c.v[3]=6; assert(!c.valid());
        for(int row=0;row<3;++row){
            Settings cfg;
            cfg.v[0]=1; // Exercise the optional immediate Play/Pause binding.
            cfg.v[row]=4;
            cfg.adjust(row,1);
            assert(cfg.valid() && cfg.v[row]==toggleVolume);
            memcpy(data,&cfg,sizeof cfg);
            Button clicks;
            clicks.cfg=decodeSettings(data,sizeof data);
            std::vector<int> actionsSeen;
            auto collect=[&](Kind kind,int held){
                int action=clicks.actionFor(kind,held);
                if(action) actionsSeen.push_back(action);
            };
            for(int i=0;i<=row;++i){
                clicks.input(i*200000,true,collect);
                clicks.input(i*200000+90000,false,collect);
            }
            clicks.advance(1500000,collect);
            if(row==0) assert(actionsSeen==std::vector<int>{toggleVolume});
            else {
                assert((actionsSeen==std::vector<int>{1,toggleVolume}));
                auto kind=row==1?Double:Triple;
                assert(followUp(kind,toggleVolume,true,true,true)==FollowUp::restore);
                assert(followUp(kind,toggleVolume,false,false,false)==FollowUp::none);
            }
            cfg.adjust(row,1); assert(cfg.v[row]==0);
            cfg.adjust(row,-1); assert(cfg.v[row]==toggleVolume);
            cfg.v[row]=6; assert(!cfg.valid());
        }
        puts("Volume toggle: single, double and triple selection, reload and dispatch OK");
        int legacy[]={2,1,3,5,350,600,20,5,1,1,5};
        for(DWORD bytes:{40u,44u}){
            auto saved=decodeSettings(legacy,bytes);
            assert(saved.v[0]==2 && saved.v[3]==toggleVolume && saved.v[4]==350 && saved.logging==1);
        }
        legacy[3]=4; legacy[10]=7;
        for(DWORD bytes:{32u,36u,40u,44u}){
            auto saved=decodeSettings(legacy,bytes);
            assert(saved.volumeStep==(bytes==44?7:5));
            assert(saved.volume==(bytes>=40));
            assert(saved.v[3]==4 && saved.logging==(bytes>=36));
        }
        assert(decodeSettings(legacy,35).v[0]==toggleVolume);
        Button sampleButton;
        sampleButton.cfg.v[3]=toggleVolume;
        sampleButton.cfg.v[5]=4000;
        std::vector<Kind> events;
        auto log=[&](Kind kind,int){events.push_back(kind);};
        sampleButton.input(0,true,log);
        sampleButton.advance(3999999,log); assert(events.size()==1);
        sampleButton.advance(4000000,log); assert(events.size()==2 && events.back()==Hold);
        sampleButton.advance(4500000,log); sampleButton.input(5000000,false,log);
        sampleButton.advance(6000000,log);
        assert((events==std::vector<Kind>{Down,Hold,Up}));
        events.clear(); sampleButton.reset();
        sampleButton.input(0,true,log); sampleButton.input(4000000,false,log);
        assert((events==std::vector<Kind>{Down,Hold,Up}));
        events.clear(); sampleButton.reset();
        sampleButton.input(0,true,log); sampleButton.input(3999999,false,log);
        assert((events==std::vector<Kind>{Down,Up,Single}));
        events.clear(); sampleButton.reset();
        sampleButton.input(0,true,log); sampleButton.input(100000,false,log);
        sampleButton.advance(799999,log); assert(events.size()==2);
        sampleButton.advance(800000,log); assert(events.back()==Single);
        assert(std::count_if(events.begin(),events.end(),pods::soundCenter)==1);
        events.clear(); sampleButton.reset();
        for(int i=0;i<3;++i){
            sampleButton.input(i*150000,true,log);
            sampleButton.input(i*150000+70000,false,log);
        }
        assert(events.back()==Up && std::count_if(events.begin(),events.end(),pods::soundCenter)==3);
        pods::buttonSounds=false;
        assert(std::none_of(events.begin(),events.end(),pods::soundCenter));
        pods::buttonSounds=true;
        assert(!pods::soundCenter(Hold) && !pods::soundCenter(Reset));
        puts("Center cue: single, triple, mute and no duplicate on release or hold OK");
        puts("Settings migration, 800 ms click and single hold toggle at 4s OK");
    }
    {
        Button btn;
        btn.cfg.v[0]=1;
        btn.cfg.v[3]=toggleVolume;
        btn.cfg.v[5]=4000;
        std::vector<int> commands;
        auto dispatch=[&](Kind kind,int held){
            int action=btn.actionFor(kind,held);
            if(action) commands.push_back(action);
        };
        auto edge=[&](int t,bool down){btn.input(t*1000LL,down,dispatch);};
        edge(0,true); edge(5,true);
        assert(commands.empty());
        edge(120,false);
        assert(commands==std::vector<int>{1});
        btn.advance(800000,dispatch);
        assert(commands==std::vector<int>{1});
        edge(900,true); edge(1000,false); edge(1100,true); edge(1200,false);
        btn.advance(1900000,dispatch);
        assert((commands==std::vector<int>{1,1,2}));
        commands.clear();
        edge(2000,true); edge(2100,false); edge(2200,true); edge(2300,false); edge(2400,true);
        assert((commands==std::vector<int>{1,3}));
        edge(2500,false); commands.clear();
        edge(3000,true); btn.advance(6999999,dispatch);
        assert(commands.empty());
        btn.advance(7000000,dispatch);
        assert(commands==std::vector<int>{toggleVolume});
        edge(7200,false);
        assert(commands==std::vector<int>{toggleVolume});
        commands.clear(); btn.cfg.v[0]=4;
        edge(8000,true); edge(8100,false); assert(commands.empty());
        btn.advance(8800000,dispatch); assert(commands==std::vector<int>{4});
        for(bool known:{false,true}){
            assert(followUp(Down,0,true,known,true)==FollowUp::none);
            assert(followUp(Double,2,true,known,true)==FollowUp::none);
            assert(followUp(Triple,3,true,known,true)==FollowUp::none);
            assert(followUp(Down,0,true,known,false)==(known?FollowUp::restore:FollowUp::none));
        }
        commands.clear(); btn.cfg.v[0]=1;
        edge(9000,true); edge(13000,false);
        assert(commands==std::vector<int>{toggleVolume});
        commands.clear(); btn.cfg.v[3]=4;
        edge(14000,true); edge(18000,false);
        assert(commands==std::vector<int>{4});
        assert(followUp(Hold,toggleVolume,true,true,true)==FollowUp::none);
        assert(followUp(Down,0,false,true,false)==FollowUp::none);
        puts("Immediate PlayPause on first short UP only, single commit, multi-click, hold and custom binding OK");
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
    puts("Gesture completion, 299/300 ms boundary, double timeout, instant triple, bounce, reset OK");
}
