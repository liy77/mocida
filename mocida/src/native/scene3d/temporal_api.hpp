#pragma once
// Private D3D12 add-on ABI, same MSVC architecture. No SDK objects cross this boundary.
struct TemporalInput {
    ID3D12GraphicsCommandList* list;
    ID3D12Resource *color, *depth;
    unsigned w,h;
    const float (*rows)[4];
    float jitterX, jitterY;
    bool reset;
};
struct TemporalAPI {
    void* (*create)(ID3D12Device*,const wchar_t*);
    int (*dispatch)(void*,const TemporalInput*);
    void (*read)(void*,void*,void*);
    void (*destroy)(void*);
};
using OpenTemporal = bool (*)(TemporalAPI*);
