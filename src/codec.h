#pragma once
#include <cstdint>

enum class Codec { unknown, alc294, acer255 };

namespace pods {
struct Hardware {
    unsigned vendor, subsystem;
    const wchar_t* adapter;
    const wchar_t* file;
    int resource;
};
constexpr Hardware hardware(Codec codec) {
    switch (codec) {
    case Codec::alc294:
        return {0x10ec0294,0x104318d3,L"VEN_10EC&DEV_0294&SUBSYS_104318D3",L"volume-ALC294.bin",294};
    case Codec::acer255:
        return {0x10ec0255,0x10251434,L"VEN_10EC&DEV_0255&SUBSYS_10251434",L"volume-ALC255.bin",255};
    default: return {};
    }
}

// Select only a previously idle ADC that became active when our exclusive
// capture pin opened. Verify the input, selector and supported gain first.
struct MicRoute {
    unsigned adc{}, selector{}, pin{};
    bool operator==(const MicRoute&) const = default;
};
template<class IO>
MicRoute activeMicRoute(const IO& hw, unsigned adc) {
    const auto stream=hw.get(adc,0xf06);
    if (!stream || stream>0xff || !(stream&0xf0)) return {};
    const auto selector=hw.get(adc,0xf02);
    if (selector!=0x22 && selector!=0x23) return {};
    const auto index=hw.get(selector,0xf01);
    if (index>=4 || index>=hw.get(selector,0xf00,14)) return {};
    const unsigned pin=(hw.get(selector,0xf02)>>(8*index))&0xff;
    if (pin!=0x18 && pin!=0x19 && pin!=0x1a) return {};
    if (!(hw.get(pin,0xf07)&0x20)) return {};
    return {adc,selector,pin};
}
// A replug may leave gain at the codec's zero-dB offset (0x97 on
// ALC294). Bit 7 is mute. The stereo override needs one restorable value.
template<class IO>
unsigned mutedAmp(const IO& hw, unsigned adc) {
    const auto caps=hw.get(adc,0xf00,9);
    if ((caps>>20 & 15)!=1 || (caps&3)!=3) return 0;
    const auto amp=hw.get((caps&8)?adc:1,0xf00,13);
    const unsigned maxGain=(amp>>8)&127;
    if (amp==0xffffffff || !(amp&0x80000000) || maxGain<0x25) return 0;
    const unsigned left=hw.get(adc,11,0x2000);
    if (left<0x80 || left>0x80+maxGain || left!=hw.get(adc,11)) return 0;
    return left;
}
template<class IO>
unsigned canUseAdc(const IO& hw, unsigned adc) {
    return hw.get(adc,0xf06)==0 ? mutedAmp(hw,adc) : 0;
}
} // namespace pods
