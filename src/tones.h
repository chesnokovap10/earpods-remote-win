#pragma once
#include <windows.h>
#include "button.h"
#include <mmsystem.h>
#include <array>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#pragma comment(lib, "winmm.lib")

namespace pods {
inline std::atomic<bool> buttonSounds{true};
inline bool soundCenter(Kind kind) {
    return kind == Down && buttonSounds.load();
}
enum class Cue { step, low, high, enabled, disabled };

// PCM, mono, 24 kHz. Keep buffers alive for asynchronous playback.
struct Tone {
    struct Header {
        char riff[4]={'R','I','F','F'};
        uint32_t size=0;
        char wave[8]={'W','A','V','E','f','m','t',' '};
        uint32_t formatSize=16;
        uint16_t pcm=1, channels=1;
        uint32_t rate=24000, bytesPerSecond=48000;
        uint16_t alignment=2, bits=16;
        char data[4]={'d','a','t','a'};
        uint32_t bytes=0;
    } header;
    static_assert(sizeof(Header)==44);
    static constexpr int maxDuration=300;
    std::array<int16_t,24*maxDuration> samples{};
    Tone(int duration,int first,int second=0,int amplitude=13500) {
        const int n=(std::clamp)(duration,1,maxDuration)*24;
        header.bytes=n*2;
        header.size=36+header.bytes;
        const int noteLength=second?n/2:n;
        for(int i=0;i<n;++i){
            const int j=i%noteLength;
            const int hz=i<noteLength?first:second;
            // Short attack and a longer tail keep the note clear over music.
            const double attack=(std::min)(1.0,j/144.0);
            const double tail=(std::min)(1.0,(noteLength-1-j)/480.0);
            const double phase=6.283185307179586*hz*j/24000;
            const double signal=0.82*std::sin(phase)+0.18*std::sin(2*phase);
            samples[i]=static_cast<int16_t>(amplitude*attack*tail*signal);
        }
    }
};
inline const Tone& waveform(Cue cue){
    static const Tone tones[]={{84,1180},{156,1450,900,26000},{106,1350,1750},
                               {300,880,1560,25500},{100,1560,880,25500}};
    return tones[static_cast<unsigned>(cue)];
}
inline bool playCue(Cue cue, bool wait=false){
    return PlaySoundW(reinterpret_cast<LPCWSTR>(&waveform(cue)),nullptr,
               SND_MEMORY|(wait?SND_SYNC:SND_ASYNC)|SND_NODEFAULT)!=FALSE;
}
} // namespace pods
