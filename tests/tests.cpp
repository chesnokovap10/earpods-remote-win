#include "session_audio.h"
#include "trace.h"
#include "volume.h"
#include <cassert>
#include <cstdio>
#include <vector>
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
    assert(state.ring[0].fastPause);
    payload[1]=0x0c000005;
    onEvent(&ev); assert(button.down<0);
    h.ProviderId=msg82;
    payload[1]=0x0400000d;
    onEvent(&ev); assert(state.presses==1);
    h.EventDescriptor.Id=53;
    onEvent(&ev); assert(state.presses==2);
    button.count=1;
    record(Down,0);
    assert(!state.ring[(state.total-1)%64].fastPause);
    button.reset();
    button.cfg.v[0]=2;
    record(Down,0);
    assert(!state.ring[(state.total-1)%64].fastPause);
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
        pods::SharedDetector sharedDetector;
        auto sample=[&](int t,float peak,float on,float off,float core=0){
            pods::Edge e{};
            e.time=t*pods::ms;
            e.peak=peak;
            return sharedDetector.classifyScores(e,idleProfile,on,off,core);
        };
        assert(sample(100,-256,.690f,-.141f)==0);
        assert(sample(242,221,.152f,.614f)==-1);
        assert(sample(365,-244,.671f,-.047f)==0);
        assert(!sample(490,-427,-.059f,.530f)); // Same polarity cannot confirm release.
        assert(!sharedDetector.repeat(1000*pods::ms));
        assert(sample(1100,9441,.882f,.320f)==1);
        assert(!sample(1239,-17062,.314f,.934f));
        assert(sample(1400,-27398,.948f,.261f)==1);
        assert(!sample(1494,-28359,.327f,.898f));
        assert(sample(1588,-26163,.949f,.244f)==1);
        assert(!sample(1698,26337,.281f,.934f));
        assert(!sharedDetector.repeat(2200*pods::ms));
        assert(!sample(2300,27000,.68f,.24f));
        assert(sample(2500,-17862*pods::sharedRawScale,.951f,.199f)==1);
        assert(!sample(2655,-76,.818f,-.469f));
        assert(sharedDetector.repeat(3000*pods::ms)==1);
        assert(!sample(3100,28826*pods::sharedRawScale,.157f,.983f));
        assert(!sharedDetector.repeat(3300*pods::ms));
        // Shared RAW with the microphone enabled. The largest
        // lobe changed sign on four presses, but not the template match.
        assert(sample(4000,2199,.861f,.368f)==1);
        assert(sharedDetector.repeat(4500*pods::ms)==1);
        assert(!sample(5229,-4485,.289f,.951f));
        assert(!sharedDetector.repeat(5400*pods::ms));
        assert(sample(6000,3467,.915f,.336f)==1);
        assert(!sample(6155,-5487,.286f,.940f));
        assert(sample(6651,2881,.895f,.370f)==1);
        assert(!sample(6932,-4868,.279f,.943f));
        assert(sample(7309,2752,.891f,.360f)==1);
        assert(!sample(7465,-5392,.256f,.938f));
        assert(!sample(7800,2752,.891f,.700f));
        assert(!sample(7900,1420,.901f,.360f));
        assert(!sharedDetector.repeat(8000*pods::ms));
        // UNMUTE 23:51:57-23:52:07: actual plus peaks at 20-26% of
        // the calibration level, followed by release and unrelated noise.
        sharedDetector={};
        assert(sample(100,-1631,.909f,.148f)==1);
        assert(!sharedDetector.repeat(599*pods::ms));
        assert(sharedDetector.repeat(600*pods::ms)==1);
        assert(sample(2538,-1282,.882f,.259f)==1);
        assert(!sample(2569,-8335,.033f,.113f));
        assert(!sharedDetector.repeat(3038*pods::ms));
        assert(!sample(4680,3140,.216f,.971f));
        assert(!sample(5725,-8368,.033f,.090f));
        assert(!sample(5834,13599,.151f,.089f));
        assert(sample(6487,-1436,.809f,.248f)==1);
        assert(sharedDetector.repeat(6987*pods::ms)==1);
        assert(!sample(9807,-4189,.146f,.740f));
        assert(!sharedDetector.repeat(10000*pods::ms));
        assert(!sample(10200,-1500,.82f,.55f));
        assert(!sample(10400,1520,.880f,.329f,.30f));
        assert(sample(10600,1520,.880f,.329f,.88f)==1);
        assert(!sample(10740,-1300,.205f,.814f));
        assert(!sharedDetector.held && !sharedDetector.repeat(11200*pods::ms));
        puts("UNMUTE: low-gain plus, repeat, release and noise OK");
        sharedDetector={};
        idleProfile.down.shift=-10;
        idleProfile.downRelease.shift=10;
        pods::Edge shifted{};
        shifted.time=8500*pods::ms;
        shifted.peak=-129;
        shifted.shift=6;
        assert(!sharedDetector.classifyScores(shifted,idleProfile,.917f,.010f));
        assert(!sharedDetector.repeat(8999*pods::ms));
        assert(!sharedDetector.repeat(9000*pods::ms));
        assert(sample(9100,143,.311f,.789f)==-1);
        assert(!sharedDetector.repeat(9300*pods::ms));
        assert(!sample(9500,-136,.836f,-.151f));
        assert(sample(9670,193,.614f,.729f)==-1);
        assert(!sharedDetector.repeat(10000*pods::ms));
        assert(!sample(10300,-152,.955f,-.167f));
        assert(!sample(10470,723,.283f,.768f));
        assert(!sharedDetector.repeat(10800*pods::ms));
        assert(!sample(11000,-70,.836f,-.151f));
        assert(sample(11170,93,.614f,.729f)==-1);
        assert(!sharedDetector.repeat(11600*pods::ms));
        // Shared RAW: these clicks previously merged into one repeat train.
        sharedDetector={};
        assert(!sample(100,-133,.679f,.056f));
        assert(sample(225,103,.590f,.701f)==-1);
        assert(!sample(659,-104,.734f,-.298f));
        assert(!sharedDetector.repeat(1159*pods::ms));
        assert(sample(2157,139,.661f,.677f)==-1);
        assert(!sharedDetector.repeat(2307*pods::ms));
        assert(!sample(2968,-108,.800f,-.270f));
        assert(sample(3094,115,.760f,.620f)==-1);
        assert(!sample(3187,-130,.761f,-.021f));
        assert(sample(3297,120,.691f,.611f)==-1);
        assert(!sample(3375,-119,.771f,-.021f));
        assert(!sharedDetector.repeat(3468*pods::ms));
        assert(sample(3500,99,.784f,.542f)==-1);
        assert(!sharedDetector.repeat(3900*pods::ms));
        assert(!sample(4100,-105,.786f,-.054f));
        assert(sample(4209,109,.677f,.474f)==-1);
        assert(!sample(4500,-105,.730f,-.226f));
        assert(sample(4670,146,.720f,.571f)==-1);
        assert(!sample(4903,-101,.778f,-.263f));
        assert(sample(5043,140,.743f,.582f)==-1);
        assert(!sample(5076,-78,.118f,.669f));
        assert(!sharedDetector.repeat(5600*pods::ms));
        puts("Volume: separate shared minus taps, hold and release OK");
        sharedDetector={};
        assert(!sample(100,-121,.583f,.062f));
        assert(sample(193,70,.503f,.628f)==-1);
        assert(!sample(802,395,.516f,.291f));
        assert(!sample(959,196,.441f,.734f));
        assert(!sample(1269,-176,.665f,.293f));
        assert(!sharedDetector.repeat(1769*pods::ms));
        assert(sample(4205,274,.610f,.637f)==-1);
        assert(!sharedDetector.repeat(4206*pods::ms));
        assert(!sample(4407,-208,.569f,.478f));
        assert(!sharedDetector.repeat(4907*pods::ms));
        assert(sample(5822,303,.654f,.578f)==-1);
        assert(!sharedDetector.repeat(5900*pods::ms));
        assert(!sample(6009,-186,.634f,.206f));
        assert(!sharedDetector.repeat(6509*pods::ms));
        assert(sample(6944,203,.649f,.575f)==-1);
        assert(!sharedDetector.repeat(7000*pods::ms));
        assert(!sample(14000,-176,.665f,.293f));
        assert(!sharedDetector.repeat(14500*pods::ms));
        assert(!sample(14600,900,.20f,.30f));
        assert(!sample(14700,274,.610f,.637f));
        assert(!sharedDetector.repeat(14800*pods::ms));
        sharedDetector={};
        assert(!sample(100,-69,.526f,.320f));
        assert(sample(257,78,.752f,.616f)==-1);
        assert(!sharedDetector.repeat(700*pods::ms));
        sharedDetector={};
        assert(!sample(100,-60,.881f,.282f));
        assert(!sharedDetector.repeat(600*pods::ms));
        assert(!sharedDetector.repeat(1600*pods::ms));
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
        pods::FrontEnd quietInput;
        int captured=0;
        for(int i=0;i<3000;i++)
            quietInput.push(i>=1500 && i<1520?18.f:0.f,[&](const pods::Edge &){++captured;},10.f);
        assert(captured==1);
        // Low-gain shared mic: replay the full and short template scores.
        sharedDetector={};
        assert(!sample(100,-44,.642f,.057f,.741f));
        assert(!sample(253,108,.396f,.196f,.470f));
        assert(sample(285,35,.036f,.601f,.647f)==-1);
        assert(!sample(500,-41,.752f,-.080f,.866f));
        assert(sample(641,39,.307f,.455f,.686f)==-1);
        assert(!sample(982,-48,.786f,-.127f,.929f));
        assert(!sample(1100,-12,.526f,-.027f,0));
        assert(!sharedDetector.repeat(1482*pods::ms));
        assert(sample(1822,35,.292f,.722f,.914f)==-1);
        assert(!sample(2975,-46,.786f,-.069f,.860f));
        assert(sample(3629,31,.124f,.635f,.949f)==-1);
        assert(!sample(5101,-53,.782f,-.029f,.804f));
        assert(sample(5320,38,.258f,.629f,.872f)==-1);
        assert(!sample(6000,-46,.521f,.170f,0));
        assert(!sample(6120,38,.258f,.629f,.872f));
        assert(!sample(7000,-41,.752f,-.080f,.866f));
        assert(!sample(7120,38,.258f,.629f,.1f));
        assert(!sharedDetector.repeat(7500*pods::ms));
        assert(!sample(10700,38,.258f,.629f,.872f));
        assert(!sample(11000,-53,.693f,-.026f,.838f));
        assert(sample(11108,69,.159f,.392f,.699f)==-1);
        assert(!sample(11500,-38,.736f,-.121f,.895f));
        assert(sample(11609,34,.284f,.575f,.388f)==-1);
        assert(!sample(11718,-30,.709f,-.073f,.871f));
        assert(!sample(11811,31,.300f,.238f,.699f));
        assert(!sharedDetector.repeat(12500*pods::ms));
        sharedDetector={};
        assert(!sample(100,-34,.716f,-.068f,.742f));
        assert(sample(195,22,.008f,.692f,.812f)==-1);
        assert(!sample(286,-26,.677f,-.044f,.706f));
        assert(sample(396,52,.062f,.511f,.631f)==-1);
        assert(!sample(1000,-47,.760f,-.094f,.876f));
        assert(sample(1139,32,-.054f,.618f,.837f)==-1);
        assert(!sample(1232,-33,.672f,-.165f,.882f));
        assert(sample(1340,56,.137f,.479f,.543f)==-1);
        assert(!sample(1433,-38,.728f,-.080f,.877f));
        assert(sample(1571,-50,.112f,.573f,.430f)==-1);
        assert(!sample(1648,-32,.684f,-.149f,.924f));
        assert(sample(1773,72,.103f,.348f,.487f)==-1);
        assert(!sample(1865,-26,.653f,-.055f,.832f));
        assert(!sharedDetector.repeat(2400*pods::ms));
        assert(!sample(4770,-26,.393f,.242f,.642f));
        // Headset idle, Chrome session inactive: a 946 ms press was lost
        // because its short-window correlation was only 0.619.
        sharedDetector={};
        assert(!sample(100,-32,.892f,-.141f,.538f));
        assert(!sharedDetector.repeat(600*pods::ms));
        assert(!sample(4200,-20,.185f,.285f,.515f));
        assert(!sample(6122,-22,.505f,-.260f,.330f));
        assert(!sample(6587,-57,.786f,.344f,.619f));
        assert(!sharedDetector.repeat(7087*pods::ms));
        assert(sample(7533,46,-.398f,.858f,.881f)==-1);
        assert(!sharedDetector.repeat(8100*pods::ms));
        assert(!sample(9000,-57,.786f,.344f,.619f));
        assert(!sample(9150,46,.2f,.55f,.80f));
        assert(!sharedDetector.repeat(9800*pods::ms));
        assert(!sample(10000,-32,.892f,-.141f,.538f));
        assert(sample(10150,31,.1f,.75f,.85f)==-1);
        puts("Volume: quiet shared minus pairs, noise and timeout OK");
        // UNMUTE 23:48:44-49. Release amplitudes can be below half
        // the onset, and recording noise can hide the 2 ms core.
        sharedDetector={};
        assert(!sample(100,-54,.757f,.104f,0));
        assert(sample(270,67,-.440f,.775f,.604f)==-1);
        assert(!sample(393,-50,.822f,.028f,0));
        assert(sample(502,61,-.135f,.836f,.686f)==-1);
        assert(!sample(1893,-53,.926f,-.050f,.867f));
        assert(sample(2018,26,-.270f,.708f,.535f)==-1);
        assert(!sample(2112,-54,.897f,-.043f,.827f));
        assert(!sample(2660,-8,.673f,-.169f,0));
        assert(!sharedDetector.repeat(3010*pods::ms));
        assert(sample(3612,25,-.366f,.775f,.403f)==-1);
        assert(!sample(4175,-55,.895f,0,.821f));
        assert(sample(4891,73,.164f,.487f,.661f)==-1);
        assert(!sample(5200,-54,.897f,-.043f,.827f));
        assert(!sample(5350,9,-.366f,.775f,.403f));
        assert(!sharedDetector.repeat(5750*pods::ms));
        assert(!sample(9000,25,-.366f,.775f,.403f));
        puts("UNMUTE: five confirmed minus pairs, no repeats on quiet noise OK");
        // UNMUTE 23:53:55.888: two small intervening peaks, then a
        // release with a clearer short-window than full-window score.
        sharedDetector={};
        assert(!sample(100,-35,.933f,-.333f,0));
        assert(!sample(162,-9,.612f,-.254f,0));
        assert(!sample(210,-10,.505f,.220f,0));
        assert(sample(272,25,-.240f,.595f,.656f)==-1);
        assert(!sample(289,109,.225f,.335f,.527f));
        assert(!sharedDetector.repeat(700*pods::ms));
        assert(!sample(800,21,.184f,.827f,0));
        assert(!sample(1000,-51,.169f,.436f,.647f));
        assert(!sample(2008,23,.085f,.710f,.808f));
        // A faint onset needs a matching core and a clear positive release.
        assert(!sample(2300,-19,.87f,.1f,.81f));
        assert(sample(2420,21,.085f,.710f,.808f)==-1);
        assert(!sample(2600,-19,.87f,.1f,.81f));
        assert(!sample(2720,21,.085f,.710f,.3f));
        assert(!sharedDetector.repeat(3200*pods::ms));
        assert(!sample(3500,-19,.87f,.1f,.2f));
        assert(!sample(3620,21,.085f,.710f,.808f));
        sharedDetector={};
        assert(!sample(100,-42,.620f,.066f,.966f));
        assert(!sharedDetector.repeat(600*pods::ms));
        assert(!sample(1581,30,.709f,.402f,.837f));
        assert(sample(1597,30,.394f,.589f,.863f)==-1);
        assert(!sample(1613,30,.394f,.589f,.863f));
        assert(!sharedDetector.repeat(2100*pods::ms));
        puts("UNMUTE: missed 172 ms minus, split release, faint pairs and orphan releases OK");
        // UNMUTE 23:58:01.537: displaced release core, clear full templates.
        sharedDetector={};
        assert(!sample(100,45,-.469f,.816f,.022f));
        assert(!sample(200,-53,.893f,-.100f,.931f));
        assert(sample(356,45,-.469f,.816f,.022f)==-1);
        assert(!sample(372,45,-.469f,.816f,.022f));
        assert(!sample(500,-53,.893f,-.100f,.931f));
        assert(!sample(656,45,.54f,.816f,.022f));
        assert(!sample(1000,-53,.893f,-.100f,.931f));
        assert(!sample(1500,45,-.469f,.816f,.022f));
        puts("UNMUTE: 156 ms tap with weak release core, duplicates and noise OK");
        // UNMUTE 23:55:34.280: the release matched its own calibration
        // but was 2.62 times louder than the press.
        sharedDetector={};
        const auto oldReleaseLevel=idleProfile.downRelease.level;
        idleProfile.downRelease.level=221.45f;
        assert(!sample(100,-81,.954f,-.037f,.976f));
        assert(sample(273,64,.540f,.847f,.903f)==-1);
        assert(!sample(1146,-82,.959f,-.043f,.981f));
        assert(!sample(1400,-10,.711f,-.129f,0));
        for(int t=1410;t<3471;t+=10) assert(!sharedDetector.repeat(t*pods::ms));
        assert(sample(3471,215,.172f,.707f,.907f)==-1);
        assert(!sample(3500,215,.172f,.707f,.907f));
        assert(!sharedDetector.repeat(4000*pods::ms));
        assert(!sample(4100,-82,.959f,-.043f,.981f));
        assert(!sample(4400,215,.172f,.707f,.1f));
        assert(!sample(4800,-82,.959f,-.043f,.981f));
        assert(!sample(5200,723,.172f,.707f,.907f));
        assert(!sample(5500,-82,.959f,-.043f,.981f));
        assert(!sample(9100,215,.172f,.707f,.907f));
        // UNMUTE 23:57:08.381, strong release after a 1966 ms hold.
        sharedDetector={};
        assert(!sample(100,376,-.134f,.625f,.513f));
        assert(!sample(200,-101,.901f,.014f,.967f));
        assert(!sample(852,-9,.650f,-.125f,0));
        assert(!sharedDetector.repeat(1800*pods::ms));
        assert(sample(2166,376,-.134f,.625f,.513f)==-1);
        assert(!sample(2351,92,-.455f,.553f,0));
        assert(!sample(2500,-101,.901f,.014f,.967f));
        assert(!sample(4466,376,.410f,.625f,.513f));
        idleProfile.downRelease.level=oldReleaseLevel;
        puts("UNMUTE: calibrated release after 2325 ms, outliers and duplicates OK");
        // An isolated impulse caused nine down steps in the shared stream.
        for(float score : {.637f,.920f,1.f}) {
            sharedDetector={};
            assert(!sample(100,-105,score,-.075f));
            assert(!sample(254,-12,.526f,-.027f));
            for(int t=600;t<=12500;t+=150)
                assert(!sharedDetector.repeat(t*pods::ms));
            assert(!sample(12600,105,.1f,.95f));
        }
        puts("Volume: shared minus requires release, no repeats on isolated pulses OK");
        idleProfile.down.shift=p.down.shift;
        idleProfile.downRelease.shift=p.downRelease.shift;
        puts("Volume: shared input gain, polarity, paired minus and release OK");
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
