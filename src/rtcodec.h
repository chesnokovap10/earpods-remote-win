#pragma once
#include <winrt/base.h>

// RtCOM64 IPropSet20080 and IPropSet. Use on an STA thread only.
namespace pods {
struct Verbs : IDispatch {
    virtual HRESULT STDMETHODCALLTYPE GetCodecAddress(DWORD *, DWORD *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SendVerb(DWORD, DWORD, DWORD, DWORD, DWORD *) = 0;
};
struct Base : IDispatch {
    virtual HRESULT STDMETHODCALLTYPE SetChannelNum(long) = 0;
    virtual HRESULT STDMETHODCALLTYPE Init(long *) = 0;
};
struct RtCodec {
    winrt::com_ptr<Verbs> codec;
    DWORD get(DWORD node, DWORD verb, DWORD arg = 0) const {
        DWORD out = 0;
        winrt::check_hresult(codec->SendVerb(0, node, verb, arg, &out));
        return out;
    }
    bool connect(DWORD vendor, DWORD subsystem) {
        GUID cls{}, iid{}, baseId{};
        CLSIDFromString(L"{C6606CA5-2108-4CAF-8E52-1953F2DBF716}", &cls);
        CLSIDFromString(L"{48A11455-E534-4E9D-9630-9C71BB97A58F}", &iid);
        CLSIDFromString(L"{CF743829-4C33-457D-82CB-A00DE3308CD5}", &baseId);
        winrt::com_ptr<Base> base;
        long ok = 0;
        return SUCCEEDED(CoCreateInstance(cls, nullptr, CLSCTX_INPROC_SERVER, iid, codec.put_void())) &&
               SUCCEEDED(codec->QueryInterface(baseId, base.put_void())) && SUCCEEDED(base->Init(&ok)) &&
               ok == 1 && get(0, 0xf00) == vendor && get(1, 0xf20) == subsystem;
    }
};
} // namespace pods
