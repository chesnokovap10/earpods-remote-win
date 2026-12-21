#pragma once
#include "rtcodec.h"

// ALC255 on Acer 1025:1434. Select a status register, never write its data.
// Restore the selector even if the data transfer fails.
template<class CodecIO>
DWORD readHeadset(CodecIO& hw){
    DWORD saved=hw.get(0x20,13);
    if(saved>0xff) return 0;
    hw.get(0x20,5,0x46);
    DWORD result;
    try{
        result=hw.get(0x20,12);
    }catch(...){
        hw.get(0x20,5,saved);
        throw;
    }
    hw.get(0x20,5,saved);
    return result;
}

struct AcerButton {
    enum Edge { none, press, release, cancel };
    bool ready=false, down=false;
    int64_t idleSince=-1, last=-1;

    Edge sample(bool plugged,DWORD value,int64_t now){
        // Wait for a stable, released CTIA headset after plug-in or resume.
        if(!plugged || (value!=0x74 && value!=0x04) || (last>=0 && now-last>250000)){
            bool reset=ready;
            *this={};
            return reset?cancel:none;
        }
        last=now;
        if(!ready){
            if(value!=0x74) idleSince=-1;
            else if(idleSince<0) idleSince=now;
            else if(now-idleSince>=250000) ready=true;
            return none;
        }
        if(down==(value==0x04)) return none;
        down=!down;
        return down?press:release;
    }
};
