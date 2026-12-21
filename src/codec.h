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
template<class IO>
bool canUseAdc(const IO& hw, unsigned adc) {
    const auto caps=hw.get(adc,0xf00,9);
    if ((caps>>20 & 15)!=1 || (caps&3)!=3 || hw.get(adc,0xf06)!=0) return false;
    const auto amp=hw.get((caps&8)?adc:1,0xf00,13);
    return amp!=0xffffffff && (amp&0x80000000) && ((amp>>8)&127)>=0x25 &&
           hw.get(adc,11,0x2000)==0x80 && hw.get(adc,11)==0x80;
}
} // namespace pods
