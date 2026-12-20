#pragma once
#include <array>
#include <cstdint>
#include <algorithm>

struct Settings {
    // single, double, triple, hold, gap, hold threshold, debounce, flush
    int v[8]{1,2,3,0,300,600,20,5};
    int logging=0; // Older settings contain just v[].
    static constexpr int lo[]{0,0,0,0,100,300,0,1};
    static constexpr int hi[]{4,4,4,4,800,2000,50,50};
    static constexpr int step[]{1,1,1,1,10,50,5,1};
    bool valid() const {
        for(int i=0;i<8;i++) if(v[i]<lo[i] || v[i]>hi[i]) return false;
        return logging==0 || logging==1;
    }
};

enum Kind { Down, Up, Single, Double, Triple, Hold, Reset, First, Commit };
struct Button {
    Settings cfg;
    int count=0;
    int64_t down=-1, up=-1, last=-1, anchor=-1;
    bool holdEligible=false;
    void reset() { count=0; down=up=last=anchor=-1; holdEligible=false; }

    template<class Emit>
    void advance(int64_t now, Emit emit) {
        if(down>=0 && now-down>=10000000) { reset(); emit(Reset,0); return; }
        if(!count || now-anchor<cfg.v[4]*1000LL) return;
        // A non-toggle single binding cannot be undone. Wait for release in that mode.
        if(count==1 && cfg.v[0]!=1 && down>=0) return;
        if(count==2) emit(Double,0);
        else emit(cfg.v[0]==1?Commit:Single,0);
        count=0;
    }

    template<class Emit>
    void input(int64_t t,bool pressed,Emit emit) {
        if(t<last) return;
        advance(t,emit);
        last=t;
        if(pressed) {
            if(down>=0 || (up>=0 && t-up<cfg.v[6]*1000LL)) return;
            down=anchor=t;
            holdEligible=(count==0);
            emit(Down,0);
            ++count;
            if(count==1 && cfg.v[0]==1) emit(First,0);
            if(count==3) { count=0; emit(Triple,0); }
        } else if(down>=0) {
            auto duration=t-down;
            down=-1; up=t;
            emit(Up,int(duration/1000));
            if(holdEligible && duration>=cfg.v[5]*1000LL) {
                if(count==1 && cfg.v[0]==1) emit(Commit,0);
                count=0;
                emit(Hold,0);
            }
            advance(t,emit);
        }
    }
};

// For players with no readable session, undo the speculative toggle before skipping.
template<class Toggle,class Skip,class Restore>
bool switchTrack(bool known,bool playing,Toggle undo,Skip skip,Restore restore){
    if(known) restore(playing);
    else if(!undo()) return false;
    return skip();
}
