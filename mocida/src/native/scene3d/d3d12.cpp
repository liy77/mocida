#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <array>
#include <map>
#include <vector>
#include <cstring>
#include <cstdio>
#include "backend.hpp"
#include "mesh_source.h"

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

ComPtr<ID3DBlob> compile(const char* entry, const char* model, const char* source = kMeshShader) {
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
    Resource materials, constants, postSource, shadowTree;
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

    void openDevice() {
        ComPtr<IDXGIFactory4> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> gpu;
            HRESULT hr = factory->EnumAdapters1(i, &gpu);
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
        D3D12_ROOT_PARAMETER bindings[6]{};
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
        bindings[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        bindings[5].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        bindings[5].Constants.ShaderRegister=2;
        bindings[5].Constants.Num32BitValues=1;
        bindings[5].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        desc.NumParameters = 6;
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
        return make(heapType, desc, heapType == D3D12_HEAP_TYPE_UPLOAD ?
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
            std::string source = sampleCount>1 ? "#define POST 1\n#define MSAA 1\n" : "#define POST 1\n#define MSAA 0\n";
            source+=kEffectsShader;
            auto v=compile("full","vs_5_1",source.c_str());
            std::string fragment=stage.fragment.empty()?source:
                std::string(sampleCount>1?"#define MSAA 1\n":"#define MSAA 0\n")+stage.fragment;
            auto p=compile("finish","ps_5_1",fragment.c_str());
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
        transition(postSource.Get(),read,dst);
    }

    void recordScene(const Frame& frame, D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv) {
        D3D12_VIEWPORT port{0, 0, float(frame.width), float(frame.height), 0, 1};
        D3D12_RECT rect{0, 0, LONG(frame.width), LONG(frame.height)};
        commands->RSSetViewports(1, &port);
        commands->RSSetScissorRects(1, &rect);
        commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        commands->ClearRenderTargetView(rtv, frame.clear, 0, nullptr);
        commands->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
        commands->SetGraphicsRootSignature(root.Get());
        ID3D12DescriptorHeap* heaps[] = {samples.Get()};
        commands->SetDescriptorHeaps(1, heaps);
        commands->SetGraphicsRoot32BitConstants(0, 16, frame.rows, 0);
        commands->SetGraphicsRoot32BitConstant(5,frame.mediaFrame,0);
        commands->SetGraphicsRootDescriptorTable(1, samples->GetGPUDescriptorHandleForHeapStart());
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands->IASetVertexBuffers(0, 1, &vertices);
        commands->IASetIndexBuffer(&indices);
        if (!materials) {
            commands->DrawIndexedInstanced(indexCount,1,0,0,0);
            return;
        }
        if (opaque>indexCount || materials->GetDesc().Width/48 != vertices.SizeInBytes/vertices.StrideInBytes)
            throw std::runtime_error("SetEffects required for changed topology");
        commands->SetGraphicsRootConstantBufferView(2,constants->GetGPUVirtualAddress());
        commands->SetGraphicsRootShaderResourceView(4,shadowTree->GetGPUVirtualAddress());
        D3D12_VERTEX_BUFFER_VIEW stream{materials->GetGPUVirtualAddress(),UINT(materials->GetDesc().Width),48};
        commands->IASetVertexBuffers(1,1,&stream);
        if (!ranges.empty()) {
            UINT first=0;
            auto drawDefault=[&](UINT end) {
                if (first < end && first < opaque) {
                    UINT stop=end < opaque ? end : opaque;
                    commands->SetPipelineState(getPipeline());
                    commands->DrawIndexedInstanced(stop-first,1,first,0,0);
                    first=stop;
                }
                if (first < end) {
                    commands->SetPipelineState(getPipeline(true));
                    commands->DrawIndexedInstanced(end-first,1,first,0,0);
                    first=end;
                }
            };
            for (const auto& r:ranges) {
                drawDefault(r.first);
                commands->SetPipelineState(r.pipeline.Get());
                commands->DrawIndexedInstanced(r.count,1,r.first,0,0);
                first=r.first+r.count;
            }
            drawDefault(indexCount);
            return;
        }
        if (opaque) commands->DrawIndexedInstanced(opaque,1,0,0,0);
        if (opaque < indexCount) {
            commands->SetPipelineState(getPipeline(true));
            commands->DrawIndexedInstanced(indexCount-opaque,1,opaque,0,0);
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
        samples = descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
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
        auto nextVS = vertex ? compile("vertMain", "vs_5_1", vertex) : vs;
        auto nextPS = fragment ? compile("fragMain", "ps_5_1", fragment) : ps;
        if (window) waitFor(tick);
        custom = true;
        vs = nextVS;
        ps = nextPS;
        for (auto& pipeline : pipelines) pipeline.Reset();
        getPipeline();
    }

    void materialPasses(uint32_t count,const UINative3DMaterialPass* passes) override {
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

    void effects(const float* data,const float* attributes,uint32_t count,uint32_t solid,const float* tree,uint32_t rows) override {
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
        uploadStream(materials,attributes,count*48,count*48);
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
        uploadStream(shadowTree,tree,rows*16,rows*16);
        if (opaque!=solid) ranges.clear();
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

    Resource animated;
    void updateGeometry(const UINative3DMesh& mesh) override {
        // This upload buffer stays alive until the last draw has completed.
        if (window) waitFor(tick);
        ranges.clear();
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

    void upload(const UINative3DMesh& mesh) override {
        if (window) waitFor(tick);
        reuse.uploaded();
        ranges.clear();
        UINT vb = mesh.vertexCount * UINT(sizeof(UINative3DVertex));
        UINT ib = mesh.indexCount * UINT(sizeof(uint32_t));
        auto cpu = buffer(vb + ib, D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RANGE noRead = {0, 0};
        void* mapped = nullptr;
        check(cpu->Map(0, &noRead, &mapped), "map geometry");
        std::memcpy(mapped, mesh.vertices, vb);
        std::memcpy(static_cast<uint8_t*>(mapped) + vb, mesh.indices, ib);
        cpu->Unmap(0, nullptr);
        D3D12_RESOURCE_DESC gpu = cpu->GetDesc();
        geometry = make(D3D12_HEAP_TYPE_DEFAULT, gpu, D3D12_RESOURCE_STATE_COPY_DEST);
        vertices = {geometry->GetGPUVirtualAddress(), vb, sizeof(UINative3DVertex)};
        indices = {geometry->GetGPUVirtualAddress() + vb, ib, DXGI_FORMAT_R32_UINT};
        indexCount = mesh.indexCount;
        texture = image(mesh.texWidth, mesh.texHeight, DXGI_FORMAT_R8G8B8A8_UNORM,
                        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        auto pixels = staging(texture, D3D12_HEAP_TYPE_UPLOAD, &layout);
        check(pixels->Map(0, &noRead, &mapped), "map albedo");
        for (uint32_t y = 0; y < mesh.texHeight; ++y)
            std::memcpy(static_cast<uint8_t*>(mapped) + y * layout.Footprint.RowPitch,
                        mesh.rgba + y * mesh.texWidth * 4, mesh.texWidth * 4);
        pixels->Unmap(0, nullptr);
        begin();
        commands->CopyBufferRegion(geometry.Get(), 0, cpu.Get(), 0, vb + ib);
        transition(geometry.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER);
        copy(texture.Get(), pixels.Get(), layout, true);
        transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        submit();
        dev->CreateShaderResourceView(texture.Get(), nullptr, samples->GetCPUDescriptorHandleForHeapStart());
    }

    void draw(const Frame& frame, uint8_t* out) override {
        if (reuse.matches(frame, sampleCount)) {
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
        begin(getPipeline());
        recordScene(frame, rtv, dsv);
        if (post) {
            finishScene(frame,postRtv->GetCPUDescriptorHandleForHeapStart());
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
        submit();
        reuse.remember(frame, sampleCount);
        packReadback(out);
    }
};
} // namespace

std::unique_ptr<Backend> createD3D12() { return std::make_unique<Direct3D>(); }
} // namespace mocida3d
