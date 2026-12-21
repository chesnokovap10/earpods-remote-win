#pragma once
#include <array>
#include <cstdint>
#include <algorithm>

constexpr int toggleVolume=5;
struct Settings {
    // single, double, triple, hold, gap, hold threshold, debounce, flush
    int v[8]{toggleVolume,2,3,0,800,3000,20,5};
    int logging=0;
    int volume=0;
    int volumeStep=5;
    int buttonSounds=1;
    static constexpr int maxVolumeStep=10;
    static constexpr int lo[]{0,0,0,0,100,300,0,1};
    static constexpr int hi[]{toggleVolume,toggleVolume,toggleVolume,toggleVolume,800,6000,50,50};
    static constexpr int step[]{1,1,1,1,10,50,5,1};
    void adjust(int row,int direction) {
        if(row>=0 && row<8){
            v[row]+=direction*step[row];
            if(v[row]>hi[row]) v[row]=lo[row];
            if(v[row]<lo[row]) v[row]=hi[row];
        } else if(row==8) logging=!logging;
        else if(row==9) volume=!volume;
        else if(row==10){
            volumeStep+=direction;
            if(volumeStep>maxVolumeStep) volumeStep=1;
            if(volumeStep<1) volumeStep=maxVolumeStep;
        } else if(row==11) buttonSounds=!buttonSounds;
    }
    bool valid() const {
        for(int i=0;i<8;i++) if(v[i]<lo[i] || v[i]>hi[i]) return false;
        return (logging==0 || logging==1) && (volume==0 || volume==1) &&
               (buttonSounds==0 || buttonSounds==1) && volumeStep>=1 && volumeStep<=maxVolumeStep;
    }
};

enum Kind { Down, Up, Single, Double, Triple, Hold, Reset };

// Never undo a pause while counting presses or dispatching a skip.
enum class FollowUp { none, restore, consumed };
inline FollowUp followUp(Kind kind,int action,bool sent,bool known,bool playing){
    if(!sent) return FollowUp::none;
    if(kind==Down && !action && known && !playing) return FollowUp::restore;
    if(kind!=Double && kind!=Triple) return FollowUp::none;
    if(action==1) return FollowUp::consumed;
    if(action==0 || action==toggleVolume) return FollowUp::restore;
    return FollowUp::none;
}

struct Button {
    Settings cfg;
    int count=0;
    int64_t down=-1, up=-1, last=-1, anchor=-1;
    void reset() { count=0; down=up=last=anchor=-1; }

    // UP is recorded before a custom hold action. A volume hold already consumed count.
    int actionFor(Kind kind,int heldMs) const {
        if(cfg.v[0]==1){
            if(kind==Up && count==1 && heldMs<cfg.v[5]) return 1;
            if(kind==Single) return 0; // the timer only closes the series
        }
        return kind>=Single && kind<=Hold ? cfg.v[kind-Single] : 0;
    }

    template<class Emit>
    void advance(int64_t now, Emit emit) {
        if(down>=0 && now-down>=10000000) { reset(); emit(Reset,0); return; }
        // Toggle while still held. Consuming the click prevents a second
        // action on release, including a delayed UP in the same ETW batch.
        if(count==1 && down>=0 && cfg.v[3]==toggleVolume && now-down>=cfg.v[5]*1000LL){
            count=0;
            emit(Hold,cfg.v[5]);
            return;
        }
        if(!count || now-anchor<cfg.v[4]*1000LL) return;
        if(count==1 && down>=0) return;
        emit(count==2?Double:Single,0);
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
            emit(Down,0);
            ++count;
            if(count==3) { count=0; emit(Triple,0); }
        } else if(down>=0) {
            auto duration=t-down;
            down=-1; up=t;
            emit(Up,int(duration/1000));
            if(count==1 && duration>=cfg.v[5]*1000LL) {
                count=0;
                emit(Hold,0);
            }
            advance(t,emit);
        }
    }
};
