#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <array>
#include <cstring>
#include <cstdio>
#include "backend.hpp"
#include "mesh_source.h"
#include "custom_pixel_d3d12.hpp"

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

ComPtr<ID3DBlob> compile(const char* entry, const char* model) {
    ComPtr<ID3DBlob> code, messages;
    HRESULT hr = D3DCompile(kMeshShader, sizeof(kMeshShader) - 1, "mesh.hlsl", nullptr, nullptr,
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
    ComPtr<ID3DBlob> vs, ps, defaultVS, defaultPS;
    std::array<std::array<ComPtr<ID3D12PipelineState>,3>, 2> pipelines;
    ComPtr<ID3D12Fence> fence;
    Event completed;
    uint64_t tick = 0;
    ComPtr<ID3D12DescriptorHeap> colors, depths;
    Resource color, depth, resolved, readback;
    struct MeshResources {
        Resource geometry, texture;
        ComPtr<ID3D12DescriptorHeap> samples;
        D3D12_VERTEX_BUFFER_VIEW vertices{};
        D3D12_INDEX_BUFFER_VIEW indices{};
        uint32_t indexCount = 0;
    };
    MeshResources meshResources;
    struct UploadFrame {
        ComPtr<ID3D12CommandAllocator> allocator;
        Resource vertexStaging, pixelStaging;
        MeshResources previous;
        uint64_t submitted = 0;
        void releaseCopies() {
            vertexStaging.Reset();
            pixelStaging.Reset();
            previous = {};
            submitted = 0;
        }
    };
    std::array<UploadFrame, 2> uploadFrames;
    size_t nextUpload = 0;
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
#ifdef MOCIDA_D3D12_TEST_WARP
        ComPtr<IDXGIAdapter1> warp;
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "enumerate WARP test adapter");
        check(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)),
              "create WARP test device");
        adapter = "WARP (software test adapter)";
#else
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
#endif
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
        D3D12_ROOT_PARAMETER bindings[2]{};
        bindings[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        bindings[0].Constants.Num32BitValues = sizeof(DrawUniforms) / sizeof(float);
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
        desc.NumParameters = 2;
        desc.pParameters = bindings;
        desc.NumStaticSamplers = 1;
        desc.pStaticSamplers = &sampler;
        desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> signature, error;
        check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &error),
              "root signature serialization");
        check(dev->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                       IID_PPV_ARGS(&root)), "root signature");
        vs = defaultVS = compile("vertMain", "vs_5_1");
        ps = defaultPS = compile("fragMain", "ps_5_1");
    }

    ID3D12PipelineState* getPipeline(bool translucent = false) {
        auto& pipeline = pipelines[translucent ? 1 : 0][sampleSlot(sampleCount)];
        if (pipeline) return pipeline.Get();
        const D3D12_INPUT_ELEMENT_DESC attrs[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
        state.pRootSignature = root.Get();
        state.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        state.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        state.InputLayout = {attrs, 3};
        state.SampleMask = UINT_MAX;
        state.SampleDesc.Count = sampleCount;
        state.NumRenderTargets = 1;
        state.RTVFormats[0] = outputFormat;
        state.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        state.RasterizerState.MultisampleEnable = sampleCount > 1;
        state.RasterizerState.DepthClipEnable = TRUE;
        state.DepthStencilState.DepthEnable = TRUE;
        state.DepthStencilState.DepthWriteMask =
            translucent ? D3D12_DEPTH_WRITE_MASK_ZERO : D3D12_DEPTH_WRITE_MASK_ALL;
        state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        auto& blend = state.BlendState.RenderTarget[0];
        blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        if (translucent) {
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
        const auto depthFlags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL |
                                D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
        return image(w, h, depthClear.Format, depthFlags,
                     D3D12_RESOURCE_STATE_DEPTH_WRITE, sampleCount, &depthClear);
    }

    void resize(const Frame& frame, D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv) {
        reuse.invalidate();
        width = frame.width;
        height = frame.height;
        color = image(width, height, outputFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                      D3D12_RESOURCE_STATE_RENDER_TARGET, sampleCount);
        depth = makeDepth(width, height);
        dev->CreateRenderTargetView(color.Get(), nullptr, rtv);
        dev->CreateDepthStencilView(depth.Get(), nullptr, dsv);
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
        if (sampleCount > 1) {
            color = image(frame.width, frame.height, outputFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                          D3D12_RESOURCE_STATE_RENDER_TARGET, sampleCount);
            dev->CreateRenderTargetView(color.Get(), nullptr, colors->GetCPUDescriptorHandleForHeapStart());
        } else color.Reset();
        depth = makeDepth(frame.width, frame.height);
        dev->CreateDepthStencilView(depth.Get(), nullptr, depths->GetCPUDescriptorHandleForHeapStart());
        swapWidth = frame.width;
        swapHeight = frame.height;
        swapSamples = sampleCount;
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
        const auto& mesh = meshResources;
        ID3D12DescriptorHeap* heaps[] = {mesh.samples.Get()};
        commands->SetDescriptorHeaps(1, heaps);
        commands->SetGraphicsRootDescriptorTable(1, mesh.samples->GetGPUDescriptorHandleForHeapStart());
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands->IASetVertexBuffers(0, 1, &mesh.vertices);
        commands->IASetIndexBuffer(&mesh.indices);
        bool blending = false;
        auto draw = [&](const UINative3DDraw* range) {
            const bool translucent = range && range->alphaMode == UI_NATIVE_3D_ALPHA_BLEND;
            if (blending != translucent) {
                commands->SetPipelineState(getPipeline(translucent));
                blending = translucent;
            }
            const auto uniforms = makeDrawUniforms(frame, range);
            commands->SetGraphicsRoot32BitConstants(0, sizeof uniforms / sizeof(float), &uniforms, 0);
            commands->DrawIndexedInstanced(range ? range->indexCount : mesh.indexCount, 1,
                                           range ? range->firstIndex : 0, 0, 0);
        };
        if (!frame.drawCount) draw(nullptr);
        for (uint32_t i = 0; i < frame.drawCount; ++i) draw(&frame.draws[i]);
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
        for (auto& slot : uploadFrames)
            check(dev->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&slot.allocator)),
                  "mesh upload allocator");
        colors = descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        depths = descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        findSampleCounts();
        createRoot();
        getPipeline();
    }

    ~Direct3D() override {
        // Async uploads can be pending even before the first draw/present.
        // Device loss is already reported at the API boundary.
        try { waitFor(tick); } catch (...) {}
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
        reapUploads();
        begin(getPipeline(), slot.allocator.Get());
        // A single direct queue orders reuse of the shared depth/MSAA targets.
        auto dsv = depths->GetCPUDescriptorHandleForHeapStart();
        auto* back = slot.target.Get();
        if (sampleCount > 1) {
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

    bool supportsMaterials() const override { return true; }
    bool supportsPbr() const override { return true; }

    void replaceShaders(ComPtr<ID3DBlob> nextVS, ComPtr<ID3DBlob> nextPS) {
        waitFor(tick); // queued work may still refer to previous PSOs
        auto oldVS = std::move(vs), oldPS = std::move(ps);
        auto oldPipelines = std::move(pipelines);
        vs = std::move(nextVS);
        ps = std::move(nextPS);
        pipelines = {};
        try {
            (void)getPipeline(false);
            (void)getPipeline(true);
        } catch (...) {
            vs = std::move(oldVS);
            ps = std::move(oldPS);
            pipelines = std::move(oldPipelines);
            throw;
        }
        reuse.invalidate();
    }

    void setPixelExpression(const char* expression, size_t bytes) override {
        auto next = bytes ? compileCustomPixelD3D12({expression, bytes},
                                                   {kMeshShader, sizeof(kMeshShader) - 1}) : defaultPS;
        replaceShaders(vs, std::move(next));
    }

    void setShaderProgram(uint32_t stage, const char* source, size_t bytes) override {
        const bool vertex = stage == UI_NATIVE_3D_SHADER_VERTEX;
        auto next = bytes ? compileCustomProgramD3D12(
            {source, bytes}, {kMeshShader, sizeof(kMeshShader) - 1},
            vertex ? CustomShaderStage::Vertex : CustomShaderStage::Pixel
        ) : (vertex ? defaultVS : defaultPS);
        if (vertex) replaceShaders(std::move(next), ps);
        else replaceShaders(vs, std::move(next));
    }

    bool supportsSampleCount(uint32_t count) const override { return (sampleMask & count) != 0; }
    void setSampleCount(uint32_t count) override {
        if (sampleCount == count) return;
        sampleCount = count;
        width = height = 0;
        reuse.invalidate();
    }

    void reapUploads() {
        const auto finished = fence->GetCompletedValue();
        for (auto& slot : uploadFrames)
            if (slot.submitted != 0 && slot.submitted <= finished) slot.releaseCopies();
    }

    void upload(const UINative3DMesh& mesh) override {
        reapUploads();
        auto& slot = uploadFrames[nextUpload];
        nextUpload = (nextUpload + 1) % uploadFrames.size();
        if (slot.submitted) {
            waitFor(slot.submitted); // bounded backpressure, not queue-wide idle
            slot.releaseCopies();
        }
        MeshResources next;
        const UINT vb = mesh.vertexCount * UINT(sizeof(UINative3DVertex));
        // The public upload validates every index against vertexCount. A
        // triangle list has no strip-cut sentinel, so 65535 is usable.
        const bool index16 = mesh.vertexCount <= 65536u;
        const UINT ib = mesh.indexCount * UINT(index16 ? sizeof(uint16_t) : sizeof(uint32_t));
        auto cpu = buffer(vb + ib, D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RANGE noRead = {0, 0};
        void* mapped = nullptr;
        check(cpu->Map(0, &noRead, &mapped), "map geometry");
        std::memcpy(mapped, mesh.vertices, vb);
        auto* indexBytes = static_cast<uint8_t*>(mapped) + vb;
        if (index16) {
            for (uint32_t i = 0; i < mesh.indexCount; ++i) {
                const auto packed = static_cast<uint16_t>(mesh.indices[i]);
                std::memcpy(indexBytes + size_t(i) * sizeof packed, &packed, sizeof packed);
            }
        } else {
            std::memcpy(indexBytes, mesh.indices, ib);
        }
        cpu->Unmap(0, nullptr);
        D3D12_RESOURCE_DESC gpu = cpu->GetDesc();
        next.geometry = make(D3D12_HEAP_TYPE_DEFAULT, gpu, D3D12_RESOURCE_STATE_COPY_DEST);
        next.vertices = {next.geometry->GetGPUVirtualAddress(), vb, sizeof(UINative3DVertex)};
        next.indices = {next.geometry->GetGPUVirtualAddress() + vb, ib,
                        index16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT};
        next.indexCount = mesh.indexCount;
        next.texture = image(mesh.texWidth, mesh.texHeight, DXGI_FORMAT_R8G8B8A8_UNORM,
                             D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        next.samples = descriptor(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        dev->CreateShaderResourceView(next.texture.Get(), nullptr, next.samples->GetCPUDescriptorHandleForHeapStart());
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        auto pixels = staging(next.texture, D3D12_HEAP_TYPE_UPLOAD, &layout);
        check(pixels->Map(0, &noRead, &mapped), "map albedo");
        for (uint32_t y = 0; y < mesh.texHeight; ++y)
            std::memcpy(static_cast<uint8_t*>(mapped) + y * layout.Footprint.RowPitch,
                        mesh.rgba + y * mesh.texWidth * 4, mesh.texWidth * 4);
        pixels->Unmap(0, nullptr);
        begin(nullptr, slot.allocator.Get());
        commands->CopyBufferRegion(next.geometry.Get(), 0, cpu.Get(), 0, vb + ib);
        transition(next.geometry.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER);
        copy(next.texture.Get(), pixels.Get(), layout, true);
        transition(next.texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        // Draws and copies share the direct queue. Keep the old mesh and
        // its immutable SRV alive until the fence following this copy;
        // the next draw can already bind the replacement mesh.
        slot.previous = std::move(meshResources);
        slot.vertexStaging = std::move(cpu);
        slot.pixelStaging = std::move(pixels);
        meshResources = std::move(next);
        execute();
        slot.submitted = signal();
        reuse.uploaded();
    }

    void draw(const Frame& frame, uint8_t* out) override {
        if (reuse.matches(frame, sampleCount)) {
            packReadback(out);
            return;
        }
        auto rtv = colors->GetCPUDescriptorHandleForHeapStart();
        auto dsv = depths->GetCPUDescriptorHandleForHeapStart();
        if (width != frame.width || height != frame.height) resize(frame, rtv, dsv);
        begin(getPipeline());
        recordScene(frame, rtv, dsv);
        if (resolved) {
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
        reapUploads();
        reuse.remember(frame, sampleCount);
        packReadback(out);
    }
};
} // namespace

std::unique_ptr<Backend> createD3D12() { return std::make_unique<Direct3D>(); }
} // namespace mocida3d
