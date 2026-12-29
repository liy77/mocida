#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <map>
#include <vector>
#include <cstring>
#include <cstdio>
#include "backend.hpp"
#include "temporal.hpp"
#include "mesh_source.h"
#ifdef MOCIDA_BUILTIN_DXBC
#include "meshVS.h"
#include "meshPS.h"
#include "effectsVS.h"
#include "effectsPS.h"
#include "screenVS.h"
#include "screenPS.h"
#include "screenMS.h"
#endif

namespace mocida3d {
namespace {
using Microsoft::WRL::ComPtr;
using Resource = ComPtr<ID3D12Resource>;
constexpr auto outputFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr UINT swapBufferCount = 2;

void check(HRESULT result, const char* operation) {
    if (SUCCEEDED(result)) return;
    char message[160];
    std::snprintf(message, sizeof message, "D3D12 %s failed (0x%08lx)", operation,
                  static_cast<unsigned long>(result));
    throw std::runtime_error(message);
}

#ifdef MOCIDA_BUILTIN_DXBC
template<size_t N> ComPtr<ID3DBlob> builtin(const BYTE (&data)[N]) {
    ComPtr<ID3DBlob> blob;
    check(D3DCreateBlob(N, &blob),"load embedded shader");
    std::memcpy(blob->GetBufferPointer(), data, N);
    return blob;
}
#endif
ComPtr<ID3DBlob> compile(const char* entry, const char* model, const char* source = kMeshShader) {
#ifdef MOCIDA_BUILTIN_DXBC
    if(source==kMeshShader) return model[0]=='v'?builtin(meshVS):builtin(meshPS);
    if(source==kEffectsShader) return model[0]=='v'?builtin(effectsVS):builtin(effectsPS);
#endif
    ComPtr<ID3DBlob> code, messages;
    HRESULT hr = D3DCompile(source, std::strlen(source), "mesh.hlsl", nullptr, nullptr,
                           entry, model, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages);
    if (FAILED(hr) && messages)
        throw std::runtime_error(static_cast<const char*>(messages->GetBufferPointer()));
    check(hr, "shader compile");
    return code;
}

struct Event {
    HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~Event() { if (handle) CloseHandle(handle); }
};

class Direct3D final : public Backend {
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3DBlob> vs, ps;
    std::array<ComPtr<ID3D12PipelineState>,3> pipelines, translucent;
    using Program = std::pair<std::string,std::string>;
    using Pipeline = ComPtr<ID3D12PipelineState>;
    struct Range { UINT first, count; Pipeline pipeline; };
    std::map<Program,std::array<Pipeline,2>> shaderCache;
    std::vector<Range> ranges;
    Changes orderedOpaque;
    std::vector<UINative3DRigidRange> rigid;

    static std::string poseSource() {
        const std::string source(kEffectsShader);
        const auto end=source.find("// END_RIGID");
        if (end==std::string::npos) throw std::runtime_error("Missing rigid shader prelude");
        return source.substr(0,end);
    }

    void clearPose() {
        static constexpr float identity[10]{};
        commands->SetGraphicsRoot32BitConstants(9,10,identity,0);
    }

    // Draw ordering is independent of physical storage. Split spans at
    // pose boundaries without reordering coplanar or transparent surfaces.
    void drawPosed(UINT first,UINT count) {
        const UINT end=first+count;
        auto it=std::lower_bound(rigid.begin(),rigid.end(),first,
            [](const UINative3DRigidRange& r,UINT p){return r.first+r.count<=p;});
        for (;it!=rigid.end() && it->first<end;++it) {
            if (first<it->first) commands->DrawInstanced(it->first-first,1,first,0);
            first=std::max(first,it->first);
            const UINT stop=std::min(end,it->first+it->count);
            if (it->pose[3]<0) {
                // Opaque order may split one overlay across multiple draws.
                const float local[10]={float(first-it->first),float(it->count),0,-1};
                commands->SetGraphicsRoot32BitConstants(9,10,local,0);
            } else commands->SetGraphicsRoot32BitConstants(9,10,it->pose,0);
            commands->DrawInstanced(stop-first,1,first,0);
            clearPose();
            first=stop;
        }
        if (first<end) commands->DrawInstanced(end-first,1,first,0);
    }
    struct Stage {
        std::string fragment;
        std::array<float,12> params{};
        ComPtr<ID3D12PipelineState> pipeline;
    };
    std::vector<Stage> stages;
    Resource ping, stageConstants;
    ComPtr<ID3D12DescriptorHeap> pingRtv;
    void postChain(uint32_t count,const float* params,const char* const* sources) override {
        if(window) waitFor(tick);
        if(stages.size()!=count) {
            stages.resize(count);
            stageConstants=buffer(512u*count,D3D12_HEAP_TYPE_UPLOAD);
        }
        for(uint32_t i=0;i<count;i++){
            auto& stage=stages[i];
            const char* code=sources[i]?sources[i]:"";
            if(stage.fragment!=code){stage.fragment=code;stage.pipeline.Reset();}
            std::memcpy(stage.params.data(),params+i*12,12*sizeof(float));
        }
        reuse.invalidate();
    }
    ComPtr<ID3D12DescriptorHeap> postViews;
    // Each stream has a persistent device allocation plus a write-only
    // staging buffer. Only dirty spans are copied on the next draw. All
    // callers fence the previous draw before reusing staging memory.
    struct Stream {
        Resource gpu, upload;
        // The staging allocation stays write-only and fenced by the same
        // command queue. Map once per allocation, including UMA/direct heaps.
        uint8_t* mapped=nullptr;
        Stream()=default;
        Stream(const Stream&)=delete;
        Stream& operator=(const Stream&)=delete;
        ~Stream() { unmap(); }
        void unmap() {
            if (mapped) upload->Unmap(0,nullptr);
            mapped=nullptr;
        }
        uint8_t* writer() {
            if (!mapped) {
                const D3D12_RANGE noRead{0,0};
                void* address=nullptr;
                check(upload->Map(0,&noRead,&address),"map streamed buffer");
                mapped=static_cast<uint8_t*>(address);
            }
            return mapped;
        }
        UINT bytes=0;
        Changes dirty;
        explicit operator bool() const { return gpu!=nullptr; }
        ID3D12Resource* operator->() const { return gpu.Get(); }
    };
    Stream linear, materials, shadowTree, skyBuffer, poseBuffer;
    bool indexed=false;
    void poseView() {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format=DXGI_FORMAT_R32_TYPELESS;
        srv.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;
        srv.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Buffer.NumElements=indexed ? poseBuffer.bytes/4 : 1;
        srv.Buffer.Flags=D3D12_BUFFER_SRV_FLAG_RAW;
        auto slot=samples->GetCPUDescriptorHandleForHeapStart();
        slot.ptr+=2*dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        dev->CreateShaderResourceView(indexed ? poseBuffer.gpu.Get() : nullptr,&srv,slot);
    }
    void bindPose() {
        auto slot=samples->GetGPUDescriptorHandleForHeapStart();
        slot.ptr+=2*dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        commands->SetGraphicsRootDescriptorTable(10,slot);
    }
    float optics[24]{0,0,0,0,1,0,0,0};
    void atmosphere(const float* options,const float* map) override {
        if(map)stage(skyBuffer,map,512*256,16);
        std::memcpy(optics,options,8*sizeof(float));
        if(!skyBuffer)optics[0]=0.f;
    }
    bool sequential=false;
    Resource constants, postSource;
    bool post = false, custom = false;
    UINT opaque = 0, postSamples = 0;
    ComPtr<ID3D12Fence> fence;
    Event completed;
    uint64_t tick = 0;
    ComPtr<ID3D12DescriptorHeap> samples, colors, depths;
    Resource geometry, texture, color, depth, resolved, readback;
    D3D12_VERTEX_BUFFER_VIEW vertices{};
    D3D12_INDEX_BUFFER_VIEW indices{};
    uint32_t indexCount = 0;
    uint32_t width = 0, height = 0;
    uint32_t sampleCount = 1;
    uint32_t sampleMask = 1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT resultLayout{};
    const uint8_t* mappedReadback = nullptr;
    ReadbackReuse reuse;
    HWND window = nullptr;
    ComPtr<IDXGISwapChain3> swapchain;
    ComPtr<ID3D12DescriptorHeap> swapRtvs;
    struct SwapFrame {
        Resource target;
        ComPtr<ID3D12CommandAllocator> allocator;
        uint64_t submitted = 0;
    };
    std::array<SwapFrame, swapBufferCount> swapFrames;
    uint32_t swapWidth = 0, swapHeight = 0, swapSamples = 0;
    UINT swapRtvStride = 0;

    // Choose by capabilities, never by PCI vendor. Upload buffers on UMA
    // already share memory. GPU_UPLOAD exposes local VRAM on supported devices.
    D3D12_HEAP_TYPE streamHeap=D3D12_HEAP_TYPE_DEFAULT;
    void chooseMemory() {
        D3D12_FEATURE_DATA_ARCHITECTURE arch{};
        const bool uma=SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE,&arch,sizeof arch)) && arch.UMA;
        if (uma) streamHeap=D3D12_HEAP_TYPE_UPLOAD;
#if defined(D3D12_SDK_VERSION) && D3D12_SDK_VERSION >= 610
        D3D12_FEATURE_DATA_D3D12_OPTIONS16 caps{};
        if (!uma && SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16,&caps,sizeof caps)) &&
            caps.GPUUploadHeapSupported) streamHeap=D3D12_HEAP_TYPE_GPU_UPLOAD;
#endif
        // These overrides allow the regression suite to exercise both paths
        // even on hardware without a CPU-visible BAR.
        wchar_t mode[16]{};
        const DWORD n=GetEnvironmentVariableW(L"MOCIDA_D3D12_UPLOAD",mode,16);
        if (n && n<16) {
            if (!wcscmp(mode,L"staged")) streamHeap=D3D12_HEAP_TYPE_DEFAULT;
            if (!wcscmp(mode,L"shared")) streamHeap=D3D12_HEAP_TYPE_UPLOAD;
        }
        if (GetEnvironmentVariableW(L"MOCIDAD_GPU_LOG",nullptr,0))
            std::fprintf(stderr,"D3D12 streams: %s (UMA=%d)\n",
                streamHeap==D3D12_HEAP_TYPE_DEFAULT?"staged":streamHeap==D3D12_HEAP_TYPE_UPLOAD?"shared":"VRAM",int(uma));
    }

    void openDevice() {
        ComPtr<IDXGIFactory4> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
        ComPtr<IDXGIFactory6> preferred;
        factory.As(&preferred);
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> gpu;
            HRESULT hr=preferred ? preferred->EnumAdapterByGpuPreference(i,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                IID_PPV_ARGS(&gpu)) : factory->EnumAdapters1(i,&gpu);
            if (preferred && FAILED(hr) && hr!=DXGI_ERROR_NOT_FOUND) {
                preferred.Reset();
                i=0;
                hr=factory->EnumAdapters1(i,&gpu);
            }
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            check(hr, "enumerate graphics adapters");
            DXGI_ADAPTER_DESC1 info{};
            check(gpu->GetDesc1(&info), "adapter details");
            if (info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            if (FAILED(D3D12CreateDevice(gpu.Get(), D3D_FEATURE_LEVEL_11_0,
                                         IID_PPV_ARGS(&dev)))) continue;
            char name[512]{};
            WideCharToMultiByte(CP_UTF8, 0, info.Description, -1, name, sizeof name, nullptr, nullptr);
            adapter = name;
            chooseMemory();
            return;
        }
        throw std::runtime_error("No D3D12 hardware adapter");
    }

    void findSampleCounts() {
        for (uint32_t count : {2u, 4u}) {
            bool supported = true;
            for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_D32_FLOAT}) {
                D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS quality{};
                quality.Format = format;
                quality.SampleCount = count;
                supported &= SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS,
                    &quality, sizeof quality)) && quality.NumQualityLevels > 0;
            }
            if (supported) sampleMask |= count;
        }
    }

    void createRoot() {
        D3D12_DESCRIPTOR_RANGE image{};
        image.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        image.NumDescriptors = 1;
        D3D12_ROOT_PARAMETER bindings[11]{};
        bindings[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        bindings[0].Constants.Num32BitValues = 16;
        // Pixel reflections reconstruct the eye from the current view on camera replay.
        bindings[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        bindings[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        bindings[1].DescriptorTable = {1, &image};
        bindings[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.MaxAnisotropy = 1;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC desc{};
        bindings[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        bindings[2].Descriptor.ShaderRegister = 1;
        bindings[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        auto depthRange = image;
        depthRange.BaseShaderRegister = 1;
        bindings[3] = bindings[1];
        bindings[3].DescriptorTable.pDescriptorRanges = &depthRange;
        bindings[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        bindings[4].Descriptor.ShaderRegister = 2;
        bindings[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        bindings[5].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        bindings[5].Constants.ShaderRegister=2;
        bindings[5].Constants.Num32BitValues=1;
        bindings[5].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        bindings[6].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        bindings[6].Constants.ShaderRegister=3;
        bindings[6].Constants.Num32BitValues=4;
        bindings[6].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        bindings[7]=bindings[4];
        bindings[7].Descriptor.ShaderRegister=3;
        bindings[7].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        bindings[8]=bindings[6];
        bindings[8].Constants.ShaderRegister=4;
        bindings[8].Constants.Num32BitValues=24;
        bindings[8].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        bindings[9]=bindings[6];
        bindings[9].Constants.ShaderRegister=5;
        bindings[9].Constants.Num32BitValues=10;
        bindings[9].ShaderVisibility=D3D12_SHADER_VISIBILITY_VERTEX;
        auto deformation=image;
        deformation.BaseShaderRegister=4;
        bindings[10]=bindings[1];
        bindings[10].ShaderVisibility=D3D12_SHADER_VISIBILITY_VERTEX;
        bindings[10].DescriptorTable.pDescriptorRanges=&deformation;
        desc.NumParameters = 11;
        desc.pParameters = bindings;
        desc.NumStaticSamplers = 1;
        desc.pStaticSamplers = &sampler;
        desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> signature, error;
        check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &error),
              "root signature serialization");
        check(dev->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                       IID_PPV_ARGS(&root)), "root signature");
        vs = compile("vertMain", "vs_5_1");
        ps = compile("fragMain", "ps_5_1");
    }

    ID3D12PipelineState* getPipeline(bool transparent = false) {
        auto& pipeline = (transparent ? translucent : pipelines)[sampleSlot(sampleCount)];
        if (pipeline) return pipeline.Get();
        return makePipeline(pipeline, vs.Get(), ps.Get(), transparent);
    }

    ID3D12PipelineState* makePipeline(Pipeline& pipeline, ID3DBlob* vertexCode,
                                     ID3DBlob* pixelCode, bool transparent) {
        const D3D12_INPUT_ELEMENT_DESC attrs[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
        state.pRootSignature = root.Get();
        state.VS = {vertexCode->GetBufferPointer(), vertexCode->GetBufferSize()};
        state.PS = {pixelCode->GetBufferPointer(), pixelCode->GetBufferSize()};
        state.InputLayout = {attrs, materials ? 6u : 3u};
        state.SampleMask = UINT_MAX;
        state.SampleDesc.Count = sampleCount;
        state.NumRenderTargets = 1;
        state.RTVFormats[0] = outputFormat;
        state.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        state.RasterizerState.MultisampleEnable = sampleCount > 1;
        state.BlendState.AlphaToCoverageEnable = sampleCount>1 && materials && !transparent && !custom;
        state.RasterizerState.DepthClipEnable = TRUE;
        state.DepthStencilState.DepthEnable = TRUE;
        state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        auto& blend = state.BlendState.RenderTarget[0];
        blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        if (transparent) {
            state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            blend.BlendEnable = TRUE;
            blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
            blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        }
        check(dev->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&pipeline)), "graphics pipeline");
        return pipeline.Get();
    }

    ComPtr<ID3D12DescriptorHeap> descriptor(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count = 1) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.NumDescriptors = count;
        desc.Type = type;
        if (type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
            desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        ComPtr<ID3D12DescriptorHeap> heap;
        check(dev->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "descriptor heap");
        return heap;
    }

    Resource make(D3D12_HEAP_TYPE heapType, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
                  const D3D12_CLEAR_VALUE* clear = nullptr) {
        D3D12_HEAP_PROPERTIES props{};
        props.Type = heapType;
        props.CreationNodeMask = props.VisibleNodeMask = 1;
        Resource resource;
        check(dev->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state,
                                            clear, IID_PPV_ARGS(&resource)), "resource allocation");
        return resource;
    }

    Resource buffer(UINT64 bytes, D3D12_HEAP_TYPE heapType) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = bytes;
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return make(heapType, desc, (heapType != D3D12_HEAP_TYPE_DEFAULT && heapType != D3D12_HEAP_TYPE_READBACK) ?
                    D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST);
    }

    Resource image(UINT w, UINT h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                   D3D12_RESOURCE_STATES state, UINT samples = 1,
                   const D3D12_CLEAR_VALUE* clear = nullptr) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = w;
        desc.Height = h;
        desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.SampleDesc.Count = samples;
        desc.Format = format;
        desc.Flags = flags;
        return make(D3D12_HEAP_TYPE_DEFAULT, desc, state, clear);
    }

    void flush(Stream& stream, D3D12_RESOURCE_STATES usage) {
        if (stream.dirty.empty()) return;
        // Buffers decay to COMMON at each ExecuteCommandLists boundary
        // and promote to COPY_DEST on the first CopyBufferRegion.
        for (auto span:stream.dirty) {
            commands->CopyBufferRegion(stream.gpu.Get(),span.first,stream.upload.Get(),span.first,span.count);
        }
        transition(stream.gpu.Get(),D3D12_RESOURCE_STATE_COPY_DEST,usage);
        stream.dirty.clear();
    }

    void stage(Stream& stream,const void* source,UINT count,UINT stride,const Changes* patch=nullptr) {
        const UINT bytes=count*stride;
        if (!stream || stream->GetDesc().Width<bytes) {
            // Growth is uncommon. Preserve device memory directly, never
            // read back the unchanged prefix from the upload heap.
            const UINT capacity=(bytes+bytes/5+65535u)&~65535u;
            Resource gpu,upload;
            // A partial grow must preserve untouched bytes. Use a GPU copy
            // into a DEFAULT heap in that case, never read write-combined RAM.
            if (streamHeap!=D3D12_HEAP_TYPE_DEFAULT && !(patch && stream)) {
                try {
                    gpu=buffer(capacity,streamHeap);
                    upload=gpu;
                } catch (const std::runtime_error&) {
                    streamHeap=D3D12_HEAP_TYPE_DEFAULT;
                }
            }
            if (!gpu) {
                gpu=buffer(capacity,D3D12_HEAP_TYPE_DEFAULT);
                upload=buffer(capacity,D3D12_HEAP_TYPE_UPLOAD);
            }
            if (patch && stream) {
                begin();
                flush(stream,D3D12_RESOURCE_STATE_COPY_SOURCE);
                commands->CopyBufferRegion(gpu.Get(),0,stream.gpu.Get(),0,stream.bytes);
                submit();
            }
            stream.unmap();
            stream.gpu=std::move(gpu);
            stream.upload=std::move(upload);
            stream.dirty.clear();
        }
        stream.bytes=bytes;
        if (patch && patch->empty()) return;
        auto* ptr=stream.writer();
        auto& dirty=stream.dirty;
        if (patch) {
            const bool pending=!dirty.empty();
            for (auto span:*patch) {
                const UINT first=span.first*stride, length=span.count*stride;
                std::memcpy(static_cast<uint8_t*>(ptr)+first,static_cast<const uint8_t*>(source)+first,length);
                dirty.push_back({first,length});
            }
            // Multiple updates before a render must compose, including
            // overlapping writes. Only the latest staged bytes matter.
            if (pending) {
                std::sort(dirty.begin(),dirty.end(),[](UploadSpan a,UploadSpan b){return a.first<b.first;});
                size_t n=0;
                for (const auto span:dirty) {
                    if (n && span.first<=dirty[n-1].first+dirty[n-1].count) {
                        auto& prev=dirty[n-1];
                        prev.count=std::max(prev.count,span.first+span.count-prev.first);
                    } else dirty[n++]=span;
                }
                dirty.resize(n);
            }
        } else {
            std::memcpy(ptr,source,bytes);
            dirty.assign(1,{0,bytes});
        }
        // Directly mapped resources stay in GENERIC_READ. No transfer/barrier.
        if (stream.gpu.Get()==stream.upload.Get()) dirty.clear();
    }

    Resource staging(const Resource& image, D3D12_HEAP_TYPE heapType,
                     D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layout) {
        auto desc = image->GetDesc();
        UINT64 bytes = 0;
        dev->GetCopyableFootprints(&desc, 0, 1, 0, layout, nullptr, nullptr, &bytes);
        return buffer(bytes, heapType);
    }

    void transition(ID3D12Resource* image, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {image, 0, from, to};
        commands->ResourceBarrier(1, &barrier);
    }

    void copy(ID3D12Resource* image, ID3D12Resource* buffer,
              const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& layout, bool upload) {
        D3D12_TEXTURE_COPY_LOCATION tex{}, linear{};
        tex.pResource = image;
        tex.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        linear.pResource = buffer;
        linear.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        linear.PlacedFootprint = layout;
        commands->CopyTextureRegion(upload ? &tex : &linear, 0, 0, 0,
                                    upload ? &linear : &tex, nullptr);
    }

    void begin(ID3D12PipelineState* pipeline = nullptr, ID3D12CommandAllocator* slot = nullptr) {
        if (!slot) slot = allocator.Get();
        check(slot->Reset(), "reset allocator");
        check(commands->Reset(slot, pipeline), "reset command list");
    }

    void execute() {
        check(commands->Close(), "close command list");
        ID3D12CommandList* lists[] = {commands.Get()};
        queue->ExecuteCommandLists(1, lists);
    }

    uint64_t signal() {
        check(queue->Signal(fence.Get(), tick + 1), "submit fence");
        return ++tick;
    }

    void waitFor(uint64_t submitted) {
        if (fence->GetCompletedValue() < submitted) {
            check(dev->GetDeviceRemovedReason(), "device status before fence");
            check(fence->SetEventOnCompletion(submitted, completed.handle), "completion event");
            if (WaitForSingleObject(completed.handle, INFINITE) != WAIT_OBJECT_0)
                throw std::runtime_error("D3D12 fence wait failed");
        }
        check(dev->GetDeviceRemovedReason(), "device status");
    }

    void submit() {
        execute();
        waitFor(signal());
    }

    // Single persistently mapped RGBA8 allocation. Use one contiguous copy
    // when D3D12's padded row pitch already equals the caller's packed stride.
    void packReadback(uint8_t* out) const {
        const size_t pitch = resultLayout.Footprint.RowPitch;
        const size_t row = size_t(width) * 4;
        const auto* pixels = mappedReadback + resultLayout.Offset;
        if (pitch == row) {
            std::memcpy(out, pixels, row * height);
            return;
        }
        for (size_t y = 0; y < height; ++y) std::memcpy(out + y * row, pixels + y * pitch, row);
    }

    void unmapReadback() {
        if (mappedReadback) {
            const D3D12_RANGE noWrite = {0, 0};
            readback->Unmap(0, &noWrite);
            mappedReadback = nullptr;
        }
    }

    Resource makeDepth(uint32_t w, uint32_t h) {
        D3D12_CLEAR_VALUE depthClear{};
        depthClear.Format = DXGI_FORMAT_D32_FLOAT;
        depthClear.DepthStencil.Depth = 1;
        return image(w, h, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                     D3D12_RESOURCE_STATE_DEPTH_WRITE, sampleCount, &depthClear);
    }

    void bindDepth(D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_DEPTH_STENCIL_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_D32_FLOAT;
        view.ViewDimension = sampleCount>1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
        dev->CreateDepthStencilView(depth.Get(), &view, handle);
        postSource.Reset();
    }

    void resize(const Frame& frame, D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv) {
        reuse.invalidate();
        width = frame.width;
        height = frame.height;
        color = image(width, height, outputFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                      D3D12_RESOURCE_STATE_RENDER_TARGET, sampleCount);
        depth = makeDepth(width, height);
        dev->CreateRenderTargetView(color.Get(), nullptr, rtv);
        bindDepth(dsv);
        if (sampleCount > 1) resolved = image(width, height, outputFormat, D3D12_RESOURCE_FLAG_NONE,
                                               D3D12_RESOURCE_STATE_RESOLVE_DEST);
        else resolved.Reset();
        unmapReadback();
        readback = staging(resolved ? resolved : color, D3D12_HEAP_TYPE_READBACK, &resultLayout);
        void* pixels = nullptr;
        check(readback->Map(0, nullptr, &pixels), "map framebuffer");
        mappedReadback = static_cast<const uint8_t*>(pixels);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE swapRtv(UINT index) const {
        auto rtv = swapRtvs->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += SIZE_T(index) * swapRtvStride;
        return rtv;
    }

    void createSwapchain(uint32_t w, uint32_t h) {
        ComPtr<IDXGIFactory4> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "swapchain factory");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = w;
        desc.Height = h;
        desc.Format = outputFormat;
        desc.SampleDesc.Count = 1; // flip swapchains are always single-sampled
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = swapBufferCount;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGISwapChain1> base;
        check(factory->CreateSwapChainForHwnd(queue.Get(), window, &desc, nullptr, nullptr, &base),
              "create HWND swapchain");
        check(base.As(&swapchain), "swapchain interface");
        check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "window association");
    }

    void resizeSwapchain(const Frame& frame) {
        const bool resizeBuffers = swapWidth != frame.width || swapHeight != frame.height;
        if (!resizeBuffers && swapSamples == sampleCount) return;
        // Prior frames may still be queued; no target or RTV can be replaced
        // until their last graphics submission has finished.
        waitFor(tick);
        if (!swapchain) {
            createSwapchain(frame.width, frame.height);
        } else if (resizeBuffers) {
            for (auto& slot : swapFrames) slot.target.Reset();
            check(swapchain->ResizeBuffers(swapBufferCount, frame.width, frame.height, outputFormat, 0),
                  "resize HWND swapchain");
        }
        if (resizeBuffers) {
            for (UINT i = 0; i < swapBufferCount; ++i) {
                auto& slot = swapFrames[i];
                check(swapchain->GetBuffer(i, IID_PPV_ARGS(&slot.target)), "swapchain backbuffer");
                dev->CreateRenderTargetView(slot.target.Get(), nullptr, swapRtv(i));
                slot.submitted = 0;
            }
        }
        if (sampleCount > 1 || post) {
            color = image(frame.width, frame.height, outputFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                          D3D12_RESOURCE_STATE_RENDER_TARGET, sampleCount);
            dev->CreateRenderTargetView(color.Get(), nullptr, colors->GetCPUDescriptorHandleForHeapStart());
        } else color.Reset();
        depth = makeDepth(frame.width, frame.height);
        bindDepth(depths->GetCPUDescriptorHandleForHeapStart());
        swapWidth = frame.width;
        swapHeight = frame.height;
        swapSamples = sampleCount;
    }

    Resource postResult;
    ComPtr<ID3D12DescriptorHeap> postRtv;
    void finishScene(const Frame& frame, D3D12_CPU_DESCRIPTOR_HANDLE dest) {
        if (postSamples!=sampleCount) for(auto& stage:stages) stage.pipeline.Reset();
        for (auto& stage:stages) if (!stage.pipeline) {
#ifdef MOCIDA_BUILTIN_DXBC
            auto v=builtin(screenVS);
            auto p=stage.fragment.empty() ? (sampleCount>1?builtin(screenMS):builtin(screenPS))
                : compile("finish","ps_5_1",(std::string(sampleCount>1?"#define MSAA 1\n":"#define MSAA 0\n")+stage.fragment).c_str());
#else
            std::string source = sampleCount>1 ? "#define POST 1\n#define MSAA 1\n" : "#define POST 1\n#define MSAA 0\n";
            source+=kEffectsShader;
            auto v=compile("full","vs_5_1",source.c_str());
            std::string fragment=stage.fragment.empty()?source:
                std::string(sampleCount>1?"#define MSAA 1\n":"#define MSAA 0\n")+stage.fragment;
            auto p=compile("finish","ps_5_1",fragment.c_str());
#endif
            D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
            state.pRootSignature=root.Get();
            state.VS={v->GetBufferPointer(),v->GetBufferSize()};
            state.PS={p->GetBufferPointer(),p->GetBufferSize()};
            state.NumRenderTargets=1;
            state.RTVFormats[0]=outputFormat;
            state.SampleDesc.Count=1;
            state.SampleMask=UINT_MAX;
            state.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
            state.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
            state.RasterizerState.DepthClipEnable=TRUE;
            state.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            state.BlendState.RenderTarget[0].RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
            check(dev->CreateGraphicsPipelineState(&state,IID_PPV_ARGS(&stage.pipeline)),"post pipeline");
            postSamples=sampleCount;
        }
        const auto src=sampleCount>1 ? D3D12_RESOURCE_STATE_RESOLVE_SOURCE : D3D12_RESOURCE_STATE_COPY_SOURCE;
        const auto dst=sampleCount>1 ? D3D12_RESOURCE_STATE_RESOLVE_DEST : D3D12_RESOURCE_STATE_COPY_DEST;
        const auto read=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        const auto step=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (!postSource) {
            postSource=image(frame.width,frame.height,outputFormat,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,dst);
            ping=image(frame.width,frame.height,outputFormat,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,read);
            pingRtv=descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_RTV,2);
            auto colorView=pingRtv->GetCPUDescriptorHandleForHeapStart();
            dev->CreateRenderTargetView(postSource.Get(),nullptr,colorView);
            colorView.ptr+=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            dev->CreateRenderTargetView(ping.Get(),nullptr,colorView);
            postViews=descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,3);
            auto h=postViews->GetCPUDescriptorHandleForHeapStart();
            dev->CreateShaderResourceView(postSource.Get(),nullptr,h);
            h.ptr+=step;
            D3D12_SHADER_RESOURCE_VIEW_DESC z{};
            z.Format=DXGI_FORMAT_R32_FLOAT;
            z.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            z.ViewDimension=sampleCount>1 ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
            if(sampleCount==1) z.Texture2D.MipLevels=1;
            dev->CreateShaderResourceView(depth.Get(),&z,h);
            h.ptr+=step;
            dev->CreateShaderResourceView(ping.Get(),nullptr,h);
        }
        commands->OMSetRenderTargets(1,&dest,FALSE,nullptr);
        transition(color.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,src);
        if(sampleCount>1) commands->ResolveSubresource(postSource.Get(),0,color.Get(),0,outputFormat);
        else commands->CopyResource(postSource.Get(),color.Get());
        transition(color.Get(),src,D3D12_RESOURCE_STATE_RENDER_TARGET);
        transition(postSource.Get(),dst,read);
        transition(depth.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,read);
        ID3D12DescriptorHeap* heaps[]={postViews.Get()};
        commands->SetDescriptorHeaps(1,heaps);
        auto depthView=postViews->GetGPUDescriptorHandleForHeapStart();
        depthView.ptr+=step;
        commands->SetGraphicsRootDescriptorTable(3,depthView);
        for(size_t i=0;i<stages.size();++i) {
            bool last=i+1==stages.size();
            auto output=dest;
            auto* temp=(i&1)?postSource.Get():ping.Get();
            if(!last){
                transition(temp,read,D3D12_RESOURCE_STATE_RENDER_TARGET);
                output=pingRtv->GetCPUDescriptorHandleForHeapStart();
                if(!(i&1)) output.ptr+=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            }
            commands->OMSetRenderTargets(1,&output,FALSE,nullptr);
            auto input=postViews->GetGPUDescriptorHandleForHeapStart();
            if(i&1) input.ptr+=2*step;
            commands->SetGraphicsRootDescriptorTable(1,input);
            commands->SetGraphicsRootConstantBufferView(2,stageConstants->GetGPUVirtualAddress()+512*i);
            commands->SetPipelineState(stages[i].pipeline.Get());
            commands->DrawInstanced(3,1,0,0);
            if(!last) transition(temp,D3D12_RESOURCE_STATE_RENDER_TARGET,read);
        }
        transition(depth.Get(),read,D3D12_RESOURCE_STATE_DEPTH_WRITE);
        transition(postSource.Get(),read,dst);
    }

    // GPU timestamps, independent of CPU wait time or DWM cadence. Only
    // enabled for synchronous offscreen renders (one in-flight command list).
    ComPtr<ID3D12QueryHeap> timings;
    Resource timingReadback;
    UINT64 timingFrequency = 0;
    bool timingChecked = false;
    std::wstring timingFile;
    void initTiming() {
        if (timingChecked) return;
        timingChecked=true;
        wchar_t path[32768];
        const DWORD n=GetEnvironmentVariableW(L"MOCIDAD_GPU_LOG",path,32768);
        if (!n || n>=32768 || FAILED(queue->GetTimestampFrequency(&timingFrequency)) || !timingFrequency) return;
        D3D12_QUERY_HEAP_DESC desc{};
        desc.Count=5;
        desc.Type=D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        if (FAILED(dev->CreateQueryHeap(&desc,IID_PPV_ARGS(&timings)))) return;
        D3D12_RESOURCE_DESC dst{};
        dst.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
        dst.Width=5*sizeof(UINT64);
        dst.Height=dst.MipLevels=dst.DepthOrArraySize=dst.SampleDesc.Count=1;
        dst.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        try {
            timingReadback=make(D3D12_HEAP_TYPE_READBACK,dst,D3D12_RESOURCE_STATE_COPY_DEST);
            timingFile.assign(path,n);
        } catch (...) { timings.Reset(); }
    }
    void timestamp(UINT i) {
        if (timings) commands->EndQuery(timings.Get(),D3D12_QUERY_TYPE_TIMESTAMP,i);
    }
    void reportTiming() {
        if(!timings)return;
        UINT64 *t=nullptr;
        const D3D12_RANGE range{0,5*sizeof(UINT64)},noWrite{0,0};
        if (FAILED(timingReadback->Map(0,&range,reinterpret_cast<void**>(&t)))) return;
        FILE* out=nullptr;
        if (!_wfopen_s(&out,timingFile.c_str(),L"ab")) {
            const auto us=[&](int i){return double(t[i+1]-t[i])*1.e6/double(timingFrequency);};
            std::fprintf(out,"%u %.2f %.2f %.2f %.2f\n",indexCount,us(0),us(1),us(2),us(3));
            std::fclose(out);
        }
        timingReadback->Unmap(0,&noWrite);
    }

    // Directional depth is copied straight into the existing StructuredBuffer.
    // The 448-byte prefix places depth at 512 while preserving the shader's
    // four float4 header rows at the beginning of its view.
    static constexpr UINT shadowBias = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 64;
    Pipeline maskedDepth, plainDepth;
    Stream extraCasters;
    Resource mapDepth, mapPacket, mapConstants;
    ComPtr<ID3D12DescriptorHeap> mapView;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT mapLayout{};
    UINT mapSide=0, packetBytes=0, extraCount=0;
    bool deviceMap=false, mapDirty=false;
    std::array<float,16> lightRows{};

    void prepareShadowPipeline() {
        if (maskedDepth && plainDepth) return;
        static constexpr char code[]=R"shadow(
cbuffer Light : register(b0) { float4 lx, ly, lz, options; }
ByteAddressBuffer coords : register(t2);
Texture2D<float4> atlas : register(t0);
float4 projectLight(float3 p, uint id, uint stride) {
    // The campaign excludes sky/floor triangles spanning more than
    // twice the local light volume. Every corner makes the same test.
    if (options.x>0) {
        uint first=(id/3)*3*stride;
        float d0=dot(lz.xyz,posedPoint(asfloat(coords.Load3(first)),(id/3)*3+0));
        float d1=dot(lz.xyz,posedPoint(asfloat(coords.Load3(first+stride)),(id/3)*3+1));
        float d2=dot(lz.xyz,posedPoint(asfloat(coords.Load3(first+2*stride)),(id/3)*3+2));
        if (max(max(d0,d1),d2)-min(min(d0,d1),d2)>2.) return float4(0,0,-1,1);
    }
    float4 q=float4(p,1.);
    return float4(dot(lx,q)*2.-1.,1.-2.*dot(ly,q),dot(lz,q),1.);
}
struct Shadow {
    float4 clipPosition : SV_Position;
    float2 uv : TEXCOORD0;
    nointerpolation float2 opacity : TEXCOORD1;
};
Shadow masked(float3 p:POSITION, float2 uv:TEXCOORD0, float2 opacity:TEXCOORD1, uint id:SV_VertexID) {
    Shadow o;
    o.clipPosition=opacity.y<=-2200.?float4(0,0,-1,1):projectLight(posedPoint(p,id),id,32);
    o.uv=uv;
    o.opacity=opacity;
    return o;
}
float4 plain(float3 p:POSITION, uint id:SV_VertexID):SV_Position {
    return projectLight(p,id,12);
}
void cutout(Shadow input) {
    if (input.opacity.y>0 && input.opacity.y<1) {
        uint2 sz;
        atlas.GetDimensions(sz.x,sz.y);
        uint2 pixel=min(uint2(saturate(input.uv)*sz),sz-1);
        float alpha=round(atlas.Load(int3(pixel,0)).a*255.);
        clip(alpha*input.opacity.x-255.*input.opacity.y);
    }
}
)shadow";
        const D3D12_INPUT_ELEMENT_DESC attrs[]={
            {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
            {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,24,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
            {"TEXCOORD",1,DXGI_FORMAT_R32G32_FLOAT,1,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0}
        };
        const auto posed=poseSource()+code;
        auto vertex=compile("masked","vs_5_1",posed.c_str());
        auto pixel=compile("cutout","ps_5_1",posed.c_str());
        auto solid=compile("plain","vs_5_1",posed.c_str());
        D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
        state.pRootSignature=root.Get();
        state.InputLayout={attrs,3};
        state.VS={vertex->GetBufferPointer(),vertex->GetBufferSize()};
        state.PS={pixel->GetBufferPointer(),pixel->GetBufferSize()};
        state.SampleMask=UINT_MAX;
        state.SampleDesc.Count=1;
        state.DSVFormat=DXGI_FORMAT_D32_FLOAT;
        state.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
        state.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
        state.RasterizerState.DepthClipEnable=TRUE;
        state.DepthStencilState.DepthEnable=TRUE;
        state.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ALL;
        state.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_LESS;
        state.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        Pipeline masked,plain;
        check(dev->CreateGraphicsPipelineState(&state,IID_PPV_ARGS(&masked)),"shadow pipeline");
        state.InputLayout.NumElements=1;
        state.VS={solid->GetBufferPointer(),solid->GetBufferSize()};
        state.PS={};
        check(dev->CreateGraphicsPipelineState(&state,IID_PPV_ARGS(&plain)),"caster pipeline");
        maskedDepth=std::move(masked);
        plainDepth=std::move(plain);
    }

    void gpuShadow(const float* xyz,uint32_t triangles) override {
        if (!sequential || custom)
            throw std::runtime_error("Shadow map requires sequential built-in vertices");
        if (window) waitFor(tick);
        prepareShadowPipeline();
        if (triangles) stage(extraCasters,xyz,3*triangles,12);
        extraCount=3*triangles;
    }

    void configureMap(const float* data,const float* tree,UINT rows) {
        const UINT n=UINT(-data[116]);
        if (mapSide!=n) {
            D3D12_CLEAR_VALUE clear{};
            clear.Format=DXGI_FORMAT_D32_FLOAT;
            clear.DepthStencil.Depth=1;
            auto tex=image(n,n,DXGI_FORMAT_D32_FLOAT,D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                           D3D12_RESOURCE_STATE_DEPTH_WRITE,1,&clear);
            const auto desc=tex->GetDesc();
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
            dev->GetCopyableFootprints(&desc,0,1,512,&layout,nullptr,nullptr,nullptr);
            if(layout.Offset!=512 || layout.Footprint.RowPitch!=4*n)
                throw std::runtime_error("Non-packed shadow map layout");
            if(!mapView) mapView=descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
            dev->CreateDepthStencilView(tex.Get(),nullptr,mapView->GetCPUDescriptorHandleForHeapStart());
            mapDepth=std::move(tex);
            mapLayout=layout;
            mapSide=n;
        }
        const UINT bytes=rows*16, capacity=shadowBias+bytes+n*n*4;
        if (!mapPacket || mapPacket->GetDesc().Width<capacity)
            mapPacket=buffer(capacity+65536,D3D12_HEAP_TYPE_DEFAULT);
        if (!mapConstants || mapConstants->GetDesc().Width<bytes)
            mapConstants=buffer(bytes+65536,D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RANGE noRead{};
        void* dst=nullptr;
        check(mapConstants->Map(0,&noRead,&dst),"map shadow parameters");
        std::memcpy(dst,tree,bytes);
        mapConstants->Unmap(0,nullptr);
        std::memcpy(lightRows.data(),tree,64);
        lightRows[12]=(data[114]==2.f)?1.f:0.f;
        packetBytes=bytes;
        mapDirty=true;
    }

    void renderShadowMap() {
        const auto vertexRead=D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        if (extraCount) flush(extraCasters,vertexRead);
        const auto dsv=mapView->GetCPUDescriptorHandleForHeapStart();
        D3D12_VIEWPORT port{0,0,float(mapSide),float(mapSide),0,1};
        D3D12_RECT rect{0,0,LONG(mapSide),LONG(mapSide)};
        commands->RSSetViewports(1,&port);
        commands->RSSetScissorRects(1,&rect);
        commands->OMSetRenderTargets(0,nullptr,FALSE,&dsv);
        commands->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,1.f,0,0,nullptr);
        commands->SetGraphicsRootSignature(root.Get());
        clearPose();
        ID3D12DescriptorHeap* heaps[]={samples.Get()};
        commands->SetDescriptorHeaps(1,heaps);
        bindPose();
        commands->SetGraphicsRootDescriptorTable(1,samples->GetGPUDescriptorHandleForHeapStart());
        commands->SetGraphicsRoot32BitConstants(0,16,lightRows.data(),0);
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        if (opaque) {
            const D3D12_VERTEX_BUFFER_VIEW streams[]={vertices,{materials->GetGPUVirtualAddress(),materials.bytes,48}};
            commands->SetPipelineState(maskedDepth.Get());
            commands->IASetVertexBuffers(0,2,streams);
            commands->SetGraphicsRootShaderResourceView(4,vertices.BufferLocation);
            drawPosed(0,opaque);
        }
        if (extraCount) {
            D3D12_VERTEX_BUFFER_VIEW stream{extraCasters->GetGPUVirtualAddress(),extraCasters.bytes,12};
            commands->SetPipelineState(plainDepth.Get());
            commands->IASetVertexBuffers(0,1,&stream);
            commands->SetGraphicsRootShaderResourceView(4,stream.BufferLocation);
            commands->DrawInstanced(extraCount,1,0,0);
        }
        transition(mapDepth.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,D3D12_RESOURCE_STATE_COPY_SOURCE);
        commands->CopyBufferRegion(mapPacket.Get(),shadowBias,mapConstants.Get(),0,64);
        copy(mapDepth.Get(),mapPacket.Get(),mapLayout,false);
        if (packetBytes>64)
            commands->CopyBufferRegion(mapPacket.Get(),512+mapSide*mapSide*4,mapConstants.Get(),64,packetBytes-64);
        transition(mapDepth.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_DEPTH_WRITE);
        transition(mapPacket.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        commands->SetPipelineState(getPipeline());
        mapDirty=false;
    }

    // One reflected view per frame. It shares the resident opaque streams,
    // uses its own depth surface and never samples its own output.
    Resource reflection,reflectionDepth;
    ComPtr<ID3D12DescriptorHeap> reflectionRtv,reflectionDsv;
    ComPtr<ID3D12PipelineState> reflectionPSO;
    static constexpr UINT mirrorWidth=512,mirrorHeight=288;
    void prepareReflection() {
        if (reflectionPSO) return;
        static constexpr char code[]=R"reflect(
cbuffer View : register(b0) { float4 rows[4]; }
cbuffer Mirror : register(b3) { float4 plane; }
Texture2D<float4> atlas:register(t0);
SamplerState bilinear:register(s0);
struct Output {
    float4 position:SV_Position;
    float2 uv:TEXCOORD0;
    float3 color:COLOR0;
    nointerpolation float2 opacity:TEXCOORD1;
    nointerpolation float4 chart:TEXCOORD2;
    float side:SV_ClipDistance0;
};
Output reflectedVertex(float3 xyz:POSITION,float3 tint:COLOR0,float2 uv:TEXCOORD0,float2 opacity:TEXCOORD1,float4 chart:TEXCOORD2,uint vertexId:SV_VertexID){
    Output o;
    o.chart=chart;
    xyz=posedPoint(xyz,vertexId);
    float d=dot(float4(xyz,1),plane);
    float4 p=float4(xyz-2.*d*plane.xyz,1.);
    o.position=float4(dot(rows[0],p),-dot(rows[1],p),dot(rows[2],p),dot(rows[3],p));
    o.uv=uv;
    o.color=tint;
    o.opacity=opacity;
    o.side=(opacity.y==-901 || opacity.y==-902 || opacity.y<=-1210 || opacity.y==1)?-1.:d-.15;
    return o;
}
float4 reflectedPixel(Output input):SV_Target {
    float2 uv=input.opacity.y==-903.?lerp(input.chart.xy,input.chart.zw,frac(input.uv)):input.uv;
    float4 tex=atlas.SampleLevel(bilinear,uv,0);
    if(input.opacity.y>0)clip(tex.a*input.opacity.x-input.opacity.y);
    float haze=smoothstep(300.,3400.,1./max(input.position.w,1.e-6));
    return float4(lerp(tex.rgb*input.color*float3(.58,.61,.66),float3(.25,.29,.34),haze),1.);
}
)reflect";
        const auto posed=poseSource()+code;
        auto vert=compile("reflectedVertex","vs_5_1",posed.c_str());
        auto frag=compile("reflectedPixel","ps_5_1",posed.c_str());
        const D3D12_INPUT_ELEMENT_DESC attrs[]={
            {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
            {"COLOR",0,DXGI_FORMAT_R32G32B32_FLOAT,0,12,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
            {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,24,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
            {"TEXCOORD",1,DXGI_FORMAT_R32G32_FLOAT,1,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
            {"TEXCOORD",2,DXGI_FORMAT_R32G32B32A32_FLOAT,1,16,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0}
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
        state.pRootSignature=root.Get();
        state.VS={vert->GetBufferPointer(),vert->GetBufferSize()};
        state.PS={frag->GetBufferPointer(),frag->GetBufferSize()};
        state.InputLayout={attrs,5};
        state.SampleMask=UINT_MAX;
        state.SampleDesc.Count=1;
        state.NumRenderTargets=1;
        state.RTVFormats[0]=outputFormat;
        state.DSVFormat=DXGI_FORMAT_D32_FLOAT;
        state.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
        state.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
        state.RasterizerState.DepthClipEnable=TRUE;
        state.DepthStencilState.DepthEnable=TRUE;
        state.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ALL;
        state.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_LESS;
        state.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        auto& blend=state.BlendState.RenderTarget[0];
        blend.SrcBlend=blend.SrcBlendAlpha=D3D12_BLEND_ONE;
        blend.DestBlend=blend.DestBlendAlpha=D3D12_BLEND_ZERO;
        blend.BlendOp=blend.BlendOpAlpha=D3D12_BLEND_OP_ADD;
        blend.LogicOp=D3D12_LOGIC_OP_NOOP;
        blend.RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
        reflection=image(mirrorWidth,mirrorHeight,outputFormat,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        reflectionDepth=image(mirrorWidth,mirrorHeight,DXGI_FORMAT_D32_FLOAT,D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,D3D12_RESOURCE_STATE_DEPTH_WRITE);
        reflectionRtv=descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        reflectionDsv=descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        dev->CreateRenderTargetView(reflection.Get(),nullptr,reflectionRtv->GetCPUDescriptorHandleForHeapStart());
        dev->CreateDepthStencilView(reflectionDepth.Get(),nullptr,reflectionDsv->GetCPUDescriptorHandleForHeapStart());
        auto slot=samples->GetCPUDescriptorHandleForHeapStart();
        slot.ptr+=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        dev->CreateShaderResourceView(reflection.Get(),nullptr,slot);
        check(dev->CreateGraphicsPipelineState(&state,IID_PPV_ARGS(&reflectionPSO)),"planar reflection");
    }
    void recordReflection(const Frame& frame) {
        prepareReflection();
        transition(reflection.Get(),D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);
        D3D12_VIEWPORT port{0,0,float(mirrorWidth),float(mirrorHeight),0,1};
        D3D12_RECT rect{0,0,LONG(mirrorWidth),LONG(mirrorHeight)};
        commands->RSSetViewports(1,&port);
        commands->RSSetScissorRects(1,&rect);
        auto target=reflectionRtv->GetCPUDescriptorHandleForHeapStart();
        auto z=reflectionDsv->GetCPUDescriptorHandleForHeapStart();
        const float clear[4]{};
        commands->OMSetRenderTargets(1,&target,FALSE,&z);
        commands->ClearRenderTargetView(target,clear,0,nullptr);
        commands->ClearDepthStencilView(z,D3D12_CLEAR_FLAG_DEPTH,1.f,0,0,nullptr);
        commands->SetGraphicsRootSignature(root.Get());
        clearPose();
        commands->SetPipelineState(reflectionPSO.Get());
        ID3D12DescriptorHeap* heaps[]={samples.Get()};
        commands->SetDescriptorHeaps(1,heaps);
        bindPose();
        commands->SetGraphicsRootDescriptorTable(1,samples->GetGPUDescriptorHandleForHeapStart());
        commands->SetGraphicsRoot32BitConstants(0,16,frame.rows,0);
        commands->SetGraphicsRoot32BitConstants(6,4,reflectionPlane,0);
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const D3D12_VERTEX_BUFFER_VIEW streams[]={vertices,{materials->GetGPUVirtualAddress(),materials.bytes,48}};
        commands->IASetVertexBuffers(0,2,streams);
        drawPosed(0,opaque);
        transition(reflection.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        commands->SetPipelineState(getPipeline());
    }

    void recordScene(const Frame& frame, D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv, bool jitter=false) {
        if (sequential) flush(linear,D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
                                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        flush(materials,D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        if (indexed) flush(poseBuffer,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (deviceMap) {
            if(mapDirty) renderShadowMap();
        } else flush(shadowTree,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const bool planar=sequential && materials && !custom && opaque && opaque<=indexCount &&
            (reflectionPlane[0]!=0 || reflectionPlane[1]!=0 || reflectionPlane[2]!=0);
        flush(skyBuffer,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if(planar) recordReflection(frame);
        if(!window) timestamp(1);
        // Apply the subpixel offset only to rasterization. The shaders recover
        // the physical eye from orthogonal camera rows, including mirror rays.
        D3D12_VIEWPORT port{jitter?temporal.jx:0.f, jitter?temporal.jy:0.f,
                            float(frame.width), float(frame.height), 0, 1};
        D3D12_RECT rect{0, 0, LONG(frame.width), LONG(frame.height)};
        commands->RSSetViewports(1, &port);
        commands->RSSetScissorRects(1, &rect);
        commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        commands->ClearRenderTargetView(rtv, frame.clear, 0, nullptr);
        commands->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
        commands->SetGraphicsRootSignature(root.Get());
        clearPose();
        ID3D12DescriptorHeap* heaps[] = {samples.Get()};
        commands->SetDescriptorHeaps(1, heaps);
        bindPose();
        commands->SetGraphicsRoot32BitConstants(0, 16, frame.rows, 0);
        commands->SetGraphicsRoot32BitConstant(5,frame.mediaFrame,0);
        commands->SetGraphicsRootShaderResourceView(7,skyBuffer?skyBuffer->GetGPUVirtualAddress():vertices.BufferLocation);
        commands->SetGraphicsRoot32BitConstants(8,24,optics,0);
        std::memcpy(optics+8,frame.rows,16*sizeof(float));
        auto view=samples->GetGPUDescriptorHandleForHeapStart();
        if(planar)view.ptr+=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        commands->SetGraphicsRootDescriptorTable(3,view);
        commands->SetGraphicsRoot32BitConstants(6,4,reflectionPlane,0);
        commands->SetGraphicsRootDescriptorTable(1, samples->GetGPUDescriptorHandleForHeapStart());
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands->IASetVertexBuffers(0, 1, &vertices);
        if (!sequential) commands->IASetIndexBuffer(&indices);
        auto drawList=[&](UINT first,UINT count) {
            if (sequential) drawPosed(first,count);
            else commands->DrawIndexedInstanced(count,1,first,0,0);
        };
        if (!materials) {
            drawList(0,indexCount);
            return;
        }
        if (opaque>indexCount || materials.bytes/48 != vertices.SizeInBytes/vertices.StrideInBytes)
            throw std::runtime_error("SetEffects required for changed topology");
        commands->SetGraphicsRootConstantBufferView(2,constants->GetGPUVirtualAddress());
        commands->SetGraphicsRootShaderResourceView(4,deviceMap ? mapPacket->GetGPUVirtualAddress()+shadowBias :
                                                        shadowTree->GetGPUVirtualAddress());
        D3D12_VERTEX_BUFFER_VIEW stream{materials->GetGPUVirtualAddress(),materials.bytes,48};
        commands->IASetVertexBuffers(1,1,&stream);
        if (!ranges.empty()) {
            UINT first=0;
            auto drawDefault=[&](UINT end) {
                if (first < end && first < opaque) {
                    UINT stop=end < opaque ? end : opaque;
                    commands->SetPipelineState(getPipeline());
                    drawList(first,stop-first);
                    first=stop;
                }
                if (first < end) {
                    commands->SetPipelineState(getPipeline(true));
                    drawList(first,end-first);
                    first=end;
                }
            };
            for (const auto& r:ranges) {
                drawDefault(r.first);
                commands->SetPipelineState(r.pipeline.Get());
                drawList(r.first,r.count);
                first=r.first+r.count;
            }
            drawDefault(indexCount);
            return;
        }
        if (!orderedOpaque.empty()) {
            for (auto span:orderedOpaque) drawList(span.first,span.count);
        } else if (opaque) drawList(0,opaque);
        if (opaque < indexCount) {
            commands->SetPipelineState(getPipeline(true));
            drawList(opaque,indexCount-opaque);
        }
    }

public:
    Direct3D() {
        if (!completed.handle) throw std::runtime_error("Could not create D3D12 event");
        openDevice();
        D3D12_COMMAND_QUEUE_DESC desc{};
        desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        check(dev->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "queue");
        check(dev->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)), "allocator");
        check(dev->CreateCommandList(0, desc.Type, allocator.Get(), nullptr,
                                     IID_PPV_ARGS(&commands)), "command list");
        check(commands->Close(), "initial close");
        check(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
        samples = descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,3);
        poseView(); // Null SRV until the first indexed pose.
        colors = descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        depths = descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        findSampleCounts();
        createRoot();
        getPipeline();
    }

    ~Direct3D() override {
        if (window) {
            // Device loss is already reported at the API boundary.
            try { waitFor(tick); } catch (...) {}
        }
        unmapReadback();
    }

    void attachWindow(UINative3DWindowKind kind, void* nativeWindow) override {
        if (kind != UI_NATIVE_3D_WINDOW_WIN32)
            throw std::runtime_error("D3D12 requires a Win32 HWND");
        HWND hwnd = static_cast<HWND>(nativeWindow);
        DWORD process = 0;
        if (!GetWindowThreadProcessId(hwnd, &process) || process != GetCurrentProcessId())
            throw std::runtime_error("D3D12 requires a live HWND owned by this process");
        swapRtvs = descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, swapBufferCount);
        swapRtvStride = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        for (auto& slot : swapFrames)
            check(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)),
                  "window frame allocator");
        window = hwnd;
    }

    bool present(const Frame& frame) override {
        RECT current{};
        if (!GetClientRect(window, &current)) throw std::runtime_error("D3D12 HWND is no longer valid");
        if (IsIconic(window) || current.right != LONG(frame.width) || current.bottom != LONG(frame.height))
            return false;
        resizeSwapchain(frame);
        const UINT index = swapchain->GetCurrentBackBufferIndex();
        auto& slot = swapFrames[index];
        waitFor(slot.submitted); // wait only to reuse this in-flight slot
        begin(getPipeline(), slot.allocator.Get());
        // A single direct queue orders reuse of the shared depth/MSAA targets.
        auto dsv = depths->GetCPUDescriptorHandleForHeapStart();
        auto* back = slot.target.Get();
        if (post) {
            recordScene(frame,colors->GetCPUDescriptorHandleForHeapStart(),dsv);
            transition(back,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET);
            finishScene(frame, swapRtv(index));
            transition(back,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_PRESENT);
        } else if (sampleCount > 1) {
            recordScene(frame, colors->GetCPUDescriptorHandleForHeapStart(), dsv);
            transition(color.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            commands->ResolveSubresource(back, 0, color.Get(), 0, outputFormat);
            transition(back, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_PRESENT);
            transition(color.Get(), D3D12_RESOURCE_STATE_RESOLVE_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        } else {
            transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
            recordScene(frame, swapRtv(index), dsv);
            transition(back, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        }
        execute();
        const HRESULT result = swapchain->Present(1, 0); // VSync, windowed flip
        // Track this submission even if Present reports a surface/device error.
        slot.submitted = signal();
        check(result, "present HWND");
        return result != DXGI_STATUS_OCCLUDED;
    }

    bool supportsSampleCount(uint32_t count) const override { return (sampleMask & count) != 0; }
    void setSampleCount(uint32_t count) override {
        if (sampleCount == count) return;
        shaderCache.clear();
        ranges.clear();
        sampleCount = count;
        width = height = 0;
        reuse.invalidate();
    }

    void shaderPass(const char* vertex, const char* fragment) override {
        if (!rigid.empty()) throw std::runtime_error("Clear rigid poses before installing a custom shader");
        auto nextVS = vertex ? compile("vertMain", "vs_5_1", vertex) : vs;
        auto nextPS = fragment ? compile("fragMain", "ps_5_1", fragment) : ps;
        if (window) waitFor(tick);
        custom = true;
        vs = nextVS;
        ps = nextPS;
        for (auto& pipeline : pipelines) pipeline.Reset();
        getPipeline();
    }

    void rigidRanges(const UINative3DRigidRange* spans,uint32_t n) override {
        if (n && (!sequential || custom || !ranges.empty() || spans[n-1].first+spans[n-1].count>opaque))
            throw std::runtime_error("Rigid transforms require opaque built-in geometry");
        if (n) rigid.assign(spans,spans+n);
        else rigid.clear();
        indexed=false;
        if (deviceMap) mapDirty=true;
        reuse.invalidate();
    }

    void indexedPose(UINT first,UINT count,const uint32_t* data,UINT points) override {
        if (!sequential || custom || !ranges.empty() || indexed || first+count>opaque)
            throw std::runtime_error("Indexed pose requires opaque built-in geometry");
        auto it=std::lower_bound(rigid.begin(),rigid.end(),first,
            [](const UINative3DRigidRange& r,UINT p){return r.first+r.count<=p;});
        if (it!=rigid.end() && it->first<first+count)
            throw std::runtime_error("Overlapping poses");
        // Repeated Present calls can overlap. Only rewrite the descriptor
        // when submitting new data and after prior readers have finished.
        if (window) waitFor(tick);
        stage(poseBuffer,data,count+points*6,4);
        rigid.insert(it,UINative3DRigidRange{first,count,{0,0,0,-1}});
        indexed=true;
        poseView();
        if (deviceMap) mapDirty=true;
        reuse.invalidate();
    }

    void opaqueOrder(const uint32_t* pairs,uint32_t n) override {
        if (!sequential || custom || !ranges.empty())
            throw std::runtime_error("Opaque order requires sequential geometry and the built-in material");
        Changes next;
        next.reserve(n);
        for (uint32_t i=0;i<n;++i) {
            const auto first=pairs[i*2], count=pairs[i*2+1];
            if (first%3 || count%3 || !count || first>=opaque || count>opaque-first)
                throw std::runtime_error("Invalid opaque triangle span");
            if (!next.empty() && next.back().first+next.back().count==first)
                next.back().count+=count;
            else next.push_back({first,count});
        }
        // Preserve the requested draw order, even for coplanar surfaces.
        auto sorted=next;
        std::sort(sorted.begin(),sorted.end(),[](UploadSpan a,UploadSpan b){return a.first<b.first;});
        UINT end=0;
        for (auto span:sorted) {
            if (span.first!=end) throw std::runtime_error("Overlapping or missing opaque spans");
            end+=span.count;
        }
        if (end!=opaque) throw std::runtime_error("Incomplete opaque coverage");
        orderedOpaque.swap(next);
        reuse.invalidate();
    }

    void materialPasses(uint32_t count,const UINative3DMaterialPass* passes) override {
        if (count && (!orderedOpaque.empty() || !rigid.empty()))
            throw std::runtime_error("Material passes cannot override opaque order or rigid poses");
        if (window) waitFor(tick);
        if (!materials) throw std::runtime_error("SetEffects must precede material passes");
        std::vector<Range> next;
        for (uint32_t i=0;i<count;++i) {
            const auto& p=passes[i];
            if (p.first<opaque && p.first+p.count>opaque)
                throw std::runtime_error("Material pass crosses opacity boundary");
            bool blend=p.first>=opaque;
            Program key{p.vertex?p.vertex:"", p.fragment?p.fragment:""};
            if (shaderCache.size()>=128 && !shaderCache.count(key)) shaderCache.clear();
            auto& pipeline=shaderCache[key][blend?1:0];
            if (!pipeline) {
                auto v=compile("vertMain","vs_5_1",p.vertex?p.vertex:kMeshShader);
                auto f=compile("fragMain","ps_5_1",p.fragment?p.fragment:kMeshShader);
                makePipeline(pipeline,v.Get(),f.Get(),blend);
            }
            next.push_back({p.first,p.count,pipeline});
        }
        ranges.swap(next);
        reuse.invalidate();
    }

    void effects(const float* data,const float* attributes,uint32_t count,uint32_t solid,const float* tree,uint32_t rows,const Changes* patch,const Changes* shadowPatch,bool gpuMap) override {
        if (window) waitFor(tick);
        auto uploadStream = [&](Resource& dest, const float* src, UINT size, UINT capacity) {
            if (!dest || dest->GetDesc().Width != capacity) dest=buffer(capacity,D3D12_HEAP_TYPE_UPLOAD);
            void* ptr=nullptr;
            const D3D12_RANGE empty{0,0};
            check(dest->Map(0,&empty,&ptr),"map effect constants");
            std::memcpy(ptr,src,size);
            dest->Unmap(0,nullptr);
        };
        bool initial=!materials;
        stage(materials,attributes,count,48,patch);
        uploadStream(constants,data,120*4,512);
        if(data[115]>0) {
            if(stages.empty()){const char* code=nullptr;postChain(1,data+4,&code);}
            void* raw=nullptr;
            const D3D12_RANGE empty{0,0};
            check(stageConstants->Map(0,&empty,&raw),"post uniforms");
            for(size_t i=0;i<stages.size();++i) {
                auto* dst=static_cast<float*>(raw)+128*i;
                std::memcpy(dst,data,120*sizeof(float));
                std::memcpy(dst+4,stages[i].params.data(),12*sizeof(float));
            }
            stageConstants->Unmap(0,nullptr);
        }
        if (gpuMap) configureMap(data,tree,rows);
        else stage(shadowTree,tree,rows,16,shadowPatch);
        deviceMap=gpuMap;
        rigid.clear(); indexed=false;
        if (opaque!=solid) { ranges.clear(); orderedOpaque.clear(); }
        opaque=solid;
        if (post!=(data[115]>0)) {
            post=data[115]>0;
            swapWidth=0;
        }
        if (initial) {
            if (!custom) {
                vs=compile("vertMain","vs_5_1",kEffectsShader);
                ps=compile("fragMain","ps_5_1",kEffectsShader);
            }
            for (auto& pipeline : pipelines) pipeline.Reset();
            getPipeline();
        }
        reuse.invalidate();
    }

    void linearGeometry(const UINative3DMesh& mesh,const Changes* patch) {
        sequential=true;
        orderedOpaque.clear(); rigid.clear(); indexed=false;
        ranges.clear();
        stage(linear,mesh.vertices,mesh.vertexCount,UINT(sizeof(UINative3DVertex)),patch);
        vertices={linear->GetGPUVirtualAddress(),linear.bytes,sizeof(UINative3DVertex)};
        indexCount=mesh.vertexCount;
        reuse.uploaded();
    }
    void updateRanges(const UINative3DMesh& mesh,const Changes& patch) override {
        if (window) waitFor(tick);
        linearGeometry(mesh,&patch);
    }

    Resource animated;
    void updateGeometry(const UINative3DMesh& mesh) override {
        // This upload buffer stays alive until the last draw has completed.
        if (window) waitFor(tick);
        ranges.clear();
        orderedOpaque.clear(); rigid.clear(); indexed=false;
        if (!mesh.indices) return linearGeometry(mesh,nullptr);
        sequential=false;
        const UINT vb = mesh.vertexCount * UINT(sizeof(UINative3DVertex));
        const UINT ib = mesh.indexCount * UINT(sizeof(uint32_t));
        if (!animated || animated->GetDesc().Width < vb + ib)
            animated = buffer(vb + ib, D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RANGE noRead = {0, 0};
        void* mapped = nullptr;
        check(animated->Map(0, &noRead, &mapped), "map animated geometry");
        std::memcpy(mapped, mesh.vertices, vb);
        std::memcpy(static_cast<unsigned char*>(mapped) + vb, mesh.indices, ib);
        animated->Unmap(0, nullptr);
        vertices = {animated->GetGPUVirtualAddress(), vb, sizeof(UINative3DVertex)};
        indices = {animated->GetGPUVirtualAddress() + vb, ib, DXGI_FORMAT_R32_UINT};
        indexCount = mesh.indexCount;
        reuse.uploaded();
    }

    Resource texStage;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    bool updateTexture(const UINative3DMesh& src,const uint32_t* boxes,UINT n) override {
        if (!texture || !texStage || src.texWidth!=texture->GetDesc().Width ||
            src.texHeight!=texture->GetDesc().Height) return false;
        if (window) waitFor(tick);
        void* raw=nullptr;
        const D3D12_RANGE noRead{0,0};
        check(texStage->Map(0,&noRead,&raw),"map atlas regions");
        auto* mapped=static_cast<uint8_t*>(raw)+layout.Offset;
        for(UINT j=0;j<n;++j) {
            const auto *b=boxes+4*j;
            for(UINT y=b[1];y<b[1]+b[3];++y)
                std::memcpy(mapped+y*layout.Footprint.RowPitch+4*b[0],src.rgba+4*(src.texWidth*y+b[0]),4*b[2]);
        }
        texStage->Unmap(0,nullptr);
        D3D12_TEXTURE_COPY_LOCATION dst{},source{};
        dst.pResource=texture.Get();
        dst.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        source.pResource=texStage.Get();
        source.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint=layout;
        begin();
        transition(texture.Get(),D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
        for(UINT j=0;j<n;++j) {
            const auto* b=boxes+4*j;
            const D3D12_BOX box{b[0],b[1],0,b[0]+b[2],b[1]+b[3],1};
            commands->CopyTextureRegion(&dst,b[0],b[1],0,&source,&box);
        }
        transition(texture.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        submit();
        reuse.invalidate();
        return true;
    }

    void upload(const UINative3DMesh& mesh) override {
        if (window) waitFor(tick);
        const D3D12_RANGE noRead = {0, 0};
        void* mapped = nullptr;
        Resource cpu;
        UINT vb = mesh.vertexCount * UINT(sizeof(UINative3DVertex));
        UINT ib = mesh.indexCount * UINT(sizeof(uint32_t));
        if (!mesh.indices) {
            linearGeometry(mesh,nullptr);
        } else {
            sequential=false;
            orderedOpaque.clear(); rigid.clear(); indexed=false;
            reuse.uploaded();
            ranges.clear();
            cpu = buffer(vb + ib, D3D12_HEAP_TYPE_UPLOAD);
            check(cpu->Map(0, &noRead, &mapped), "map geometry");
            std::memcpy(mapped, mesh.vertices, vb);
            std::memcpy(static_cast<uint8_t*>(mapped) + vb, mesh.indices, ib);
            cpu->Unmap(0, nullptr);
            geometry = make(D3D12_HEAP_TYPE_DEFAULT, cpu->GetDesc(), D3D12_RESOURCE_STATE_COPY_DEST);
            vertices = {geometry->GetGPUVirtualAddress(), vb, sizeof(UINative3DVertex)};
            indices = {geometry->GetGPUVirtualAddress() + vb, ib, DXGI_FORMAT_R32_UINT};
            indexCount = mesh.indexCount;
        }
        const bool resizeAtlas=!texture || texture->GetDesc().Width!=mesh.texWidth ||
                               texture->GetDesc().Height!=mesh.texHeight;
        if (resizeAtlas) {
            texture = image(mesh.texWidth, mesh.texHeight, DXGI_FORMAT_R8G8B8A8_UNORM,
                            D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
            texStage=staging(texture,D3D12_HEAP_TYPE_UPLOAD,&layout);
        }
        check(texStage->Map(0, &noRead, &mapped), "map albedo");
        const UINT row=mesh.texWidth*4;
        if (row==layout.Footprint.RowPitch)
            std::memcpy(mapped,mesh.rgba,size_t(row)*mesh.texHeight);
        else for (uint32_t y=0;y<mesh.texHeight;++y)
            std::memcpy(static_cast<uint8_t*>(mapped) + y * layout.Footprint.RowPitch,
                        mesh.rgba + y * row, row);
        texStage->Unmap(0, nullptr);
        begin();
        if (!sequential) {
            commands->CopyBufferRegion(geometry.Get(), 0, cpu.Get(), 0, vb + ib);
            transition(geometry.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER);
        }
        if (!resizeAtlas)
            transition(texture.Get(),D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
        copy(texture.Get(), texStage.Get(), layout, true);
        transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        submit();
        if (resizeAtlas)
            dev->CreateShaderResourceView(texture.Get(), nullptr, samples->GetCPUDescriptorHandleForHeapStart());
    }

    Temporal temporal;
    void draw(const Frame& target, uint8_t* out) override {
        intermediate.clear();
        Frame frame=target;
        const bool upscale=post && temporal.prepare(dev.Get(),target,frame);
        if (!upscale && reuse.matches(frame, sampleCount)) {
            packReadback(out);
            return;
        }
        auto rtv = colors->GetCPUDescriptorHandleForHeapStart();
        auto dsv = depths->GetCPUDescriptorHandleForHeapStart();
        if (width != frame.width || height != frame.height) resize(frame, rtv, dsv);
        if(post && !postSource) {
            postResult=image(width,height,outputFormat,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,D3D12_RESOURCE_STATE_RENDER_TARGET);
            postRtv=descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            dev->CreateRenderTargetView(postResult.Get(),nullptr,postRtv->GetCPUDescriptorHandleForHeapStart());
        }
        initTiming();
        begin(getPipeline());
        timestamp(0);
        recordScene(frame, rtv, dsv, upscale);
        if(upscale) {
            D3D12_VIEWPORT full{0,0,float(frame.width),float(frame.height),0,1};
            commands->RSSetViewports(1,&full);
        }
        timestamp(2);
        if (post) {
            finishScene(frame,postRtv->GetCPUDescriptorHandleForHeapStart());
            if(upscale) {
                const TemporalInput input{commands.Get(),postResult.Get(),depth.Get(),
                    target.width,target.height,target.rows,temporal.jx,temporal.jy,resetHistory};
                resetHistory=false;
                const int count=temporal.api.dispatch(temporal.ctx,&input);
                if(timings) {
                    timestamp(3);
                    timestamp(4);
                    commands->ResolveQueryData(timings.Get(),D3D12_QUERY_TYPE_TIMESTAMP,0,5,timingReadback.Get(),0);
                }
                submit();
                reportTiming();
                reuse.invalidate();
                if(count>0) {
                    if(count==2) intermediate.resize(size_t(target.width)*target.height);
                    temporal.api.read(temporal.ctx,out,count==2?intermediate.data():nullptr);
                    return;
                }
                std::fprintf(stderr,"Mocida: temporal dispatch failed, retrying natively\n");
                temporal.close();
                width=height=0;
                draw(target,out);
                return;
            }
            timestamp(3);
            transition(postResult.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
            copy(postResult.Get(),readback.Get(),resultLayout,false);
            transition(postResult.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);
        } else if (resolved) {
            transition(color.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            commands->ResolveSubresource(resolved.Get(), 0, color.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            transition(color.Get(), D3D12_RESOURCE_STATE_RESOLVE_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            transition(resolved.Get(), D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            copy(resolved.Get(), readback.Get(), resultLayout, false);
            transition(resolved.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        } else {
            transition(color.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
            copy(color.Get(), readback.Get(), resultLayout, false);
            transition(color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
        if(timings){
            if(!post)timestamp(3);
            timestamp(4);
            commands->ResolveQueryData(timings.Get(),D3D12_QUERY_TYPE_TIMESTAMP,0,5,timingReadback.Get(),0);
        }
        submit();
        reportTiming();
        reuse.remember(frame, sampleCount);
        packReadback(out);
    }
};
} // namespace

std::unique_ptr<Backend> createD3D12() { return std::make_unique<Direct3D>(); }
} // namespace mocida3d
