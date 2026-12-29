#pragma once
#include "temporal_api.hpp"
#include <cmath>

namespace mocida3d {
// Only the worker requesting interpolation consumes this optional second image.
// Never route an intermediate frame into screenshots or a different thread.
inline thread_local std::vector<uint32_t> intermediate;
inline thread_local bool resetHistory = false;
struct Temporal {
    HMODULE dll = nullptr;
    TemporalAPI api{};
    void* ctx = nullptr;
    bool tried = false;
    UINT sequence = 0;
    float jx = 0, jy = 0;
    ~Temporal() { close(); }
    void close() {
        if (ctx) api.destroy(ctx);
        ctx = nullptr;
        if (dll) FreeLibrary(dll);
        dll = nullptr;
    }
    static float radical(unsigned n, unsigned base) {
        float weight = 1, v = 0;
        for (; n; n /= base) {
            weight /= base;
            v += (n % base) * weight;
        }
        return v - .5f;
    }
    bool prepare(ID3D12Device* dev, const Frame& target, Frame& frame) {
        if (target.width < 640 || target.height < 360 ||
            (target.rows[3][0]==0 && target.rows[3][1]==0 && target.rows[3][2]==0)) return false;
        if (!tried) {
            tried = true;
            wchar_t mode[16]{};
            auto length=GetEnvironmentVariableW(L"MOCIDA_UPSCALE",mode,16);
            if (!length || length>=16 ||
                (_wcsicmp(mode,L"dlss") && _wcsicmp(mode,L"fsr") && _wcsicmp(mode,L"auto"))) return false;
            wchar_t exe[32768];
            auto len=GetModuleFileNameW(nullptr,exe,32768);
            if(!len || len>=32768) return false;
            std::wstring path(exe,len);
            path.resize(path.find_last_of(L"\\/")+1);
            path+=L"mocida-gpu\\MocidaTemporal.dll";
            dll=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
            auto open=dll ? reinterpret_cast<OpenTemporal>(GetProcAddress(dll,"MocidaTemporal1")) : nullptr;
            if(open && open(&api)) ctx=api.create(dev,mode);
            if(!ctx){
                std::fprintf(stderr,"Mocida: temporal provider unavailable, keeping native resolution\n");
                close();
            }
        }
        if(!ctx) return false;
        const auto targetW=target.width, targetH=target.height;
        frame.width=(targetW*2+1)/3;
        frame.height=(targetH*2+1)/3;
        sequence=sequence%18+1;
        jx=radical(sequence,2); jy=radical(sequence,3);
        return true;
    }
};
}
extern "C" void UINative3D_BeginTemporalFrame(int reset) {
    mocida3d::resetHistory = reset != 0;
    mocida3d::intermediate.clear();
}
extern "C" int UINative3D_TakeIntermediate(uint32_t* argb, size_t count) {
    auto& data=mocida3d::intermediate;
    if(!argb || !count || count!=data.size()) return 0;
    for(size_t i=0;i<count;++i){
        uint32_t v=data[i];
        argb[i]=0xff000000u | ((v&255)<<16) | (v&0xff00) | ((v>>16)&255);
    }
    data.clear();
    return 1;
}
