#pragma once
#include "codec.h"
#include "volume_detector.h"
#include <windows.h>
#include <shlobj.h>
#include <string>

namespace pods {
inline bool embeddedProfile(Codec codec, Profile &seed) {
    auto spec=hardware(codec);
    if (!spec.file) return false;
    auto resource=FindResourceW(nullptr,MAKEINTRESOURCEW(spec.resource),MAKEINTRESOURCEW(10));
    if (!resource || SizeofResource(nullptr,resource)!=sizeof(Profile)) return false;
    auto data=LockResource(LoadResource(nullptr,resource));
    if (!data) return false;
    memcpy(&seed,data,sizeof seed);
    return seed.version==0x45505203 && seed.valid();
}

// A local calibration always wins. Never replace a damaged file or use
// another codec's local profile. volume.bin predates support for ALC255.
inline bool loadProfile(const std::wstring& dir, Codec codec, Profile &profile) {
    auto spec=hardware(codec);
    if (dir.empty() || !spec.file) return false;
    auto file=dir+L"\\"+spec.file;
    if (GetFileAttributesW(file.c_str())==INVALID_FILE_ATTRIBUTES) {
        if (GetLastError()!=ERROR_FILE_NOT_FOUND && GetLastError()!=ERROR_PATH_NOT_FOUND) return false;
        auto rc=SHCreateDirectoryExW(nullptr,dir.c_str(),nullptr);
        if (rc!=ERROR_SUCCESS && rc!=ERROR_ALREADY_EXISTS && rc!=ERROR_FILE_EXISTS) return false;
        auto legacy=dir+L"\\volume.bin";
        if (codec==Codec::alc294 && GetFileAttributesW(legacy.c_str())!=INVALID_FILE_ATTRIBUTES) {
            if (!CopyFileW(legacy.c_str(),file.c_str(),TRUE)) return false;
        } else {
            Profile seed{};
            if (!embeddedProfile(codec,seed)) return false;
            auto out=CreateFileW(file.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
            if (out==INVALID_HANDLE_VALUE) return false;
            DWORD written=0;
            bool ok=WriteFile(out,&seed,sizeof seed,&written,nullptr) && written==sizeof seed;
            CloseHandle(out);
            if (!ok) { DeleteFileW(file.c_str()); return false; }
        }
    }
    FILE* in=nullptr;
    if (_wfopen_s(&in,file.c_str(),L"rb")) return false;
    bool ok=readProfile(in,profile);
    fclose(in);
    return ok;
}
} // namespace pods
