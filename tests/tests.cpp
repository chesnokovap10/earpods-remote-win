#include "trace.h"
#include <cassert>
#include <cstdio>
#include <vector>
int main(){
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
    payload[1]=0x0c000005;
    onEvent(&ev); assert(button.down<0);
    h.ProviderId=msg82;
    payload[1]=0x0400000d;
    onEvent(&ev); assert(state.presses==1);
    h.EventDescriptor.Id=53;
    onEvent(&ev); assert(state.presses==2);
    puts("Synthetic WPP filters: 9882 / 9888 / malformed / unplug OK");
    Settings defaults;
    assert(defaults.valid() && defaults.logging==0);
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
