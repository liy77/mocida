// Optional SDK adapter. The native scene library itself has no vendor dependency.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <chrono>
#include <cstdio>
#include <algorithm>
#include <memory>
#include <string>
#include <stdexcept>
#include <nvsdk_ngx_helpers_d3d.h>
#include <api/include/dx12/ffx_api_dx12.h>
#include <api/include/ffx_api_loader.h>
#include <upscalers/include/ffx_upscale.h>
#include <framegeneration/include/ffx_framegeneration.h>
#include "../temporal_api.hpp"

namespace {
using namespace DirectX;
using Microsoft::WRL::ComPtr;
using Resource = ComPtr<ID3D12Resource>;
using Clock = std::chrono::steady_clock;
using List = ID3D12GraphicsCommandList;
constexpr auto compute = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
void check(HRESULT result) {
    if (FAILED(result)) {
        std::fprintf(stderr,"Mocida temporal HRESULT %08x\n",unsigned(result));
        throw std::runtime_error("D3D12");
    }
}
void barrier(List* list, ID3D12Resource* image, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Transition={image,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};
    list->ResourceBarrier(1,&b);
}
struct Output {
    Resource tex, staging;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    void copy(List* list) {
        barrier(list,tex.Get(),uav,D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION dst{},src{};
        dst.pResource=staging.Get();
        dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint=layout;
        src.pResource=tex.Get();
        src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
        barrier(list,tex.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,uav);
    }
    void read(void* dest) {
        void* mapped=nullptr;
        auto& f=layout.Footprint;
        if(FAILED(staging->Map(0,nullptr,&mapped))) {
            memset(dest,0,size_t(f.Width)*4*f.Height);
            return;
        }
        auto data=static_cast<unsigned char*>(mapped)+layout.Offset;
        for(UINT y=0;y<f.Height;++y)
            memcpy(static_cast<unsigned char*>(dest)+size_t(y)*4*f.Width,data+size_t(y)*f.RowPitch,4*f.Width);
        D3D12_RANGE noWrites{};
        staging->Unmap(0,&noWrites);
    }
};

// Camera reprojection in unjittered pixel coordinates. Depth is positive
// forward [0,1]. The rasterizer flips row 1, so screen Y increases down.
constexpr char reproject[]=R"(
cbuffer State:register(b0) {
    row_major float4x4 previousFromCurrent;
    float2 dims, jitter;
};
#if MULTI
Texture2DMS<float> inputDepth:register(t0);
#else
Texture2D<float> inputDepth:register(t0);
#endif
RWTexture2D<float2> vectors:register(u0);
RWTexture2D<float> linearSample:register(u1);
[numthreads(8,8,1)]
void main(uint3 tid:SV_DispatchThreadID) {
    if(any(tid.xy>=dims)) return;
    int2 xy=tid.xy;
#if MULTI
    float z=inputDepth.Load(xy,0);
#else
    float z=inputDepth.Load(int3(xy,0));
#endif
    float2 ndc=(xy+.5-jitter)*2/dims-1;
    float4 old=mul(previousFromCurrent,float4(ndc,z,1));
    vectors[xy]=old.w>1e-5 ? clamp((old.xy/old.w-ndc)*.5,-1.,1.)*dims : 0.;
    linearSample[xy]=z;
}
)";
struct Context {
    ID3D12Device* dev;
    HMODULE amd=nullptr;
    ffxFunctions fn{};
    ffxContext fsr=nullptr, fg=nullptr;
    NVSDK_NGX_Handle* dlss=nullptr;
    NVSDK_NGX_Parameter* params=nullptr;
    bool ngx=false,nvidia=false,generate=false;
    UINT w=0,h=0,W=0,H=0,samples=0;
    uint64_t frame=0;
    Clock::time_point last{};
    XMFLOAT4X4 previous{};
    XMFLOAT3 oldEye{};
    Output finalImage,mid;
    Resource velocity,z;
    ComPtr<ID3D12DescriptorHeap> table;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;

    void release() {
        if(fg) fn.DestroyContext(&fg,nullptr);
        if(fsr) fn.DestroyContext(&fsr,nullptr);
        if(dlss) NVSDK_NGX_D3D12_ReleaseFeature(dlss);
        fg=fsr=nullptr;
        dlss=nullptr;
        frame=0;
    }
    ~Context() {
        release();
        if(params) NVSDK_NGX_D3D12_DestroyParameters(params);
        if(ngx) NVSDK_NGX_D3D12_Shutdown1(dev);
        if(amd) FreeLibrary(amd);
    }
    bool init(ID3D12Device* device,const wchar_t* mode) {
        dev=device;
        wchar_t value[8]{};
        generate=GetEnvironmentVariableW(L"MOCIDA_FRAME_GENERATION",value,8)==1 && value[0]=='1';
        if(_wcsicmp(mode,L"fsr")) {
            wchar_t path[MAX_PATH]{};
            if(GetTempPathW(MAX_PATH,path)<MAX_PATH) {
                NVSDK_NGX_FeatureCommonInfo info{};
                wchar_t folder[32768]{};
                auto length=GetModuleFileNameW(nullptr,folder,32768);
                if(!length || length>=32768 || !wcsrchr(folder,L'\\')) return false;
                *wcsrchr(folder,L'\\')=0;
                const wchar_t* paths[]={folder};
                info.PathListInfo={paths,1};
                if(GetEnvironmentVariableW(L"MOCIDA_NGX_LOG",nullptr,0)) {
                    info.LoggingInfo.LoggingCallback=[](const char* line,NVSDK_NGX_Logging_Level,NVSDK_NGX_Feature){
                        std::fprintf(stderr,"%s\n",line);
                    };
                    info.LoggingInfo.MinimumLoggingLevel=NVSDK_NGX_LOGGING_LEVEL_VERBOSE;
                    info.LoggingInfo.DisableOtherLoggingSinks=true;
                }
                auto result=NVSDK_NGX_D3D12_Init_with_ProjectID("a1ea93ee-aa2e-41e1-a675-824a71252af9",
                    NVSDK_NGX_ENGINE_TYPE_CUSTOM,"1.0",path,dev,&info);
                ngx=NVSDK_NGX_SUCCEED(result);
                int available=0;
                if(ngx && NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_GetCapabilityParameters(&params)))
                    params->Get(NVSDK_NGX_Parameter_SuperSampling_Available,&available);
                nvidia=available!=0;
                if(!nvidia) {
                    int code=0,update=0;
                    if(params) {
                        params->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult,&code);
                        params->Get(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver,&update);
                    }
                    std::fprintf(stderr,"Mocida: DLSS unavailable (NGX %x, feature %x, driver %d)\n",unsigned(result),code,update);
                }
            }
            if(!nvidia && !_wcsicmp(mode,L"dlss")) return false;
        }
        if(!nvidia || generate) {
            wchar_t exe[32768];
            auto len=GetModuleFileNameW(nullptr,exe,32768);
            if(!len || len>=32768) return false;
            std::wstring path(exe,len);
            path.resize(path.find_last_of(L"\\/")+1);
            path+=L"mocida-gpu\\amd_fidelityfx_loader_dx12.dll";
            amd=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
            if(amd) ffxLoadFunctions(&fn,amd);
            if(!fn.CreateContext || !fn.Query || !fn.Dispatch || !fn.Configure || !fn.DestroyContext) {
                generate=false;
                return nvidia;
            }
        }
        return true;
    }
    void makeResource(Resource& output,D3D12_RESOURCE_DESC desc,bool buffer=false) {
        D3D12_HEAP_PROPERTIES props{};
        props.Type=buffer?D3D12_HEAP_TYPE_READBACK:D3D12_HEAP_TYPE_DEFAULT;
        props.CreationNodeMask=props.VisibleNodeMask=1;
        check(dev->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,&desc,
            buffer?D3D12_RESOURCE_STATE_COPY_DEST:uav,nullptr,IID_PPV_ARGS(output.ReleaseAndGetAddressOf())));
    }
    void texture(Resource& out,UINT x,UINT y,DXGI_FORMAT format) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width=x; desc.Height=y;
        desc.DepthOrArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        desc.Format=format;
        desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        makeResource(out,desc);
    }
    void allocate(Output& out) {
        texture(out.tex,W,H,DXGI_FORMAT_R8G8B8A8_UNORM);
        auto desc=out.tex->GetDesc();
        UINT64 bytes=0;
        dev->GetCopyableFootprints(&desc,0,1,0,&out.layout,nullptr,nullptr,&bytes);
        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        buffer.Width=bytes;
        buffer.MipLevels=buffer.DepthOrArraySize=buffer.SampleDesc.Count=buffer.Height=1;
        makeResource(out.staging,buffer,true);
    }
    void buildVectors() {
        texture(velocity,w,h,DXGI_FORMAT_R16G16_FLOAT);
        texture(z,w,h,DXGI_FORMAT_R32_FLOAT);
        D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,3,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        check(dev->CreateDescriptorHeap(&heap,IID_PPV_ARGS(table.ReleaseAndGetAddressOf())));
        D3D12_DESCRIPTOR_RANGE ranges[]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0},{D3D12_DESCRIPTOR_RANGE_TYPE_UAV,2,0,0,1}};
        D3D12_ROOT_PARAMETER args[2]{};
        args[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        args[0].DescriptorTable={2,ranges};
        args[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        args[1].Constants={0,0,20};
        D3D12_ROOT_SIGNATURE_DESC desc{2,args};
        ComPtr<ID3DBlob> serialized,cs,errors;
        check(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&serialized,&errors));
        check(dev->CreateRootSignature(0,serialized->GetBufferPointer(),serialized->GetBufferSize(),IID_PPV_ARGS(root.ReleaseAndGetAddressOf())));
        D3D_SHADER_MACRO defs[]={{"MULTI",samples>1?"1":"0"},{nullptr,nullptr}};
        auto hr=D3DCompile(reproject,sizeof(reproject)-1,nullptr,defs,nullptr,"main","cs_5_1",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&cs,&errors);
        if(FAILED(hr)&&errors) std::fprintf(stderr,"%s\n",(char*)errors->GetBufferPointer());
        check(hr);
        D3D12_COMPUTE_PIPELINE_STATE_DESC state{};
        state.pRootSignature=root.Get();
        state.CS={cs->GetBufferPointer(),cs->GetBufferSize()};
        check(dev->CreateComputePipelineState(&state,IID_PPV_ARGS(pipeline.ReleaseAndGetAddressOf())));
    }
    bool createAMD(ffxContext& ctx,ffxApiHeader& header) {
        ffxCreateBackendDX12Desc backend{{FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12},dev};
        // Describe the API used to build the caller, without forcing the
        // version of the actual effect chosen by the signed AMD loader.
        ffxCreateContextDescUpscaleVersion upVersion{
            {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION,&backend.header},FFX_UPSCALER_VERSION};
        ffxCreateContextDescFrameGenerationVersion fgVersion{
            {FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION,&backend.header},FFX_FRAMEGENERATION_VERSION};
        header.pNext=header.type==FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE ?
            &upVersion.header : &fgVersion.header;
        auto err=fn.CreateContext(&ctx,&header,nullptr);
        if(err) { std::fprintf(stderr,"Mocida FSR create %u\n",err); return false; }
        ffxQueryGetProviderVersion query{{FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION}};
        fn.Query(&ctx,&query.header);
        std::fprintf(stderr,"Mocida FSR provider: %s\n",query.versionName?query.versionName:"unspecified");
        return true;
    }
    bool setup(const TemporalInput& in) {
        auto size=in.color->GetDesc();
        UINT aa=in.depth->GetDesc().SampleDesc.Count;
        if(w==size.Width && h==size.Height && W==in.w && H==in.h && samples==aa) return true;
        release();
        w=UINT(size.Width); h=size.Height; W=in.w; H=in.h; samples=aa;
        buildVectors();
        allocate(finalImage);
        if(nvidia) {
            NVSDK_NGX_DLSS_Create_Params desc{};
            desc.Feature.InWidth=w; desc.Feature.InHeight=h;
            desc.Feature.InTargetWidth=W; desc.Feature.InTargetHeight=H;
            desc.Feature.InPerfQualityValue=NVSDK_NGX_PerfQuality_Value_MaxQuality;
            desc.InFeatureCreateFlags=NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
            auto result=NGX_D3D12_CREATE_DLSS_EXT(in.list,1,1,&dlss,params,&desc);
            if(NVSDK_NGX_FAILED(result)) {
                std::fprintf(stderr,"Mocida NGX create %x\n",unsigned(result));
                return false;
            }
        } else {
            ffxCreateContextDescUpscale desc{{FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE}};
            desc.maxRenderSize={w,h};
            desc.maxUpscaleSize={W,H};
            if(!createAMD(fsr,desc.header)) return false;
        }
        if(generate) {
            ffxCreateContextDescFrameGeneration desc{{FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION}};
            desc.displaySize={W,H};
            desc.maxRenderSize={w,h};
            desc.backBufferFormat=FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
            generate=createAMD(fg,desc.header);
            if(generate) allocate(mid);
        }
        std::fprintf(stderr,"Mocida %s Quality %ux%u -> %ux%u, %ux MSAA, FG=%d\n",
            nvidia?"DLSS":"FSR",w,h,W,H,samples,int(generate));
        return true;
    }
    void vectors(const TemporalInput& in,FXMMATRIX projection) {
        auto list=in.list;
        auto handle=table->GetCPUDescriptorHandleForHeapStart();
        auto step=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format=DXGI_FORMAT_R32_FLOAT;
        d.ViewDimension=samples>1?D3D12_SRV_DIMENSION_TEXTURE2DMS:D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if(samples==1) d.Texture2D.MipLevels=1;
        dev->CreateShaderResourceView(in.depth,&d,handle);
        handle.ptr+=step;
        dev->CreateUnorderedAccessView(velocity.Get(),nullptr,nullptr,handle);
        handle.ptr+=step;
        dev->CreateUnorderedAccessView(z.Get(),nullptr,nullptr,handle);
        struct { XMFLOAT4X4 transform; float dims[2],jitter[2]; } data{};
        XMStoreFloat4x4(&data.transform,projection);
        data.dims[0]=float(w); data.dims[1]=float(h);
        data.jitter[0]=in.jitterX; data.jitter[1]=in.jitterY;
        barrier(list,in.depth,D3D12_RESOURCE_STATE_DEPTH_WRITE,compute);
        ID3D12DescriptorHeap* heaps[]={table.Get()};
        list->SetDescriptorHeaps(1,heaps);
        list->SetComputeRootSignature(root.Get());
        list->SetPipelineState(pipeline.Get());
        list->SetComputeRootDescriptorTable(0,table->GetGPUDescriptorHandleForHeapStart());
        list->SetComputeRoot32BitConstants(1,20,&data,0);
        list->Dispatch((w+7)/8,(h+7)/8,1);
        barrier(list,in.depth,compute,D3D12_RESOURCE_STATE_DEPTH_WRITE);
        barrier(list,velocity.Get(),uav,compute);
        barrier(list,z.Get(),uav,compute);
        barrier(list,in.color,D3D12_RESOURCE_STATE_RENDER_TARGET,compute);
    }
    bool synthesize(List* list,ffxDispatchDescFrameGenerationPrepareV2& prep) {
        FfxApiRect2D rect{0,0,int(W),int(H)};
        ffxConfigureDescFrameGeneration config{{FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION}};
        config.flags=FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
        config.frameGenerationEnabled=true;
        config.generationRect=rect;
        config.frameID=frame;
        auto err=fn.Configure(&fg,&config.header);
        if(!err) err=fn.Dispatch(&fg,&prep.header);
        if(!err) {
            barrier(list,finalImage.tex.Get(),uav,compute);
            ffxDispatchDescFrameGeneration gen{{FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION}};
            gen.commandList=list;
            gen.frameID=frame; gen.reset=prep.reset;
            gen.numGeneratedFrames=1;
            gen.generationRect=rect;
            gen.backbufferTransferFunction=FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
            gen.presentColor=ffxApiGetResourceDX12(finalImage.tex.Get());
            gen.outputs[0]=ffxApiGetResourceDX12(mid.tex.Get(),FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
            err=fn.Dispatch(&fg,&gen.header);
            barrier(list,finalImage.tex.Get(),compute,uav);
        }
        if(err) {
            std::fprintf(stderr,"Mocida: FSR frame generation unavailable (%u)\n",err);
            generate=false;
        }
        return !err && !prep.reset;
    }
    int dispatch(const TemporalInput& in) {
        if(!setup(in)) return 0;
        auto now=Clock::now();
        auto elapsed=std::chrono::duration<float,std::milli>(now-last).count();
        last=now;
        XMFLOAT4X4 rows;
        memcpy(&rows,in.rows,sizeof(rows));
        XMMATRIX current=XMLoadFloat4x4(&rows);
        XMMATRIX prior=XMLoadFloat4x4(&previous);
        auto axis=[&](int i){return XMVector3Normalize(XMVectorSetW(current.r[i],0));};
        auto dot=[](XMVECTOR a,XMVECTOR b){return XMVectorGetX(XMVector3Dot(a,b));};
        auto forward=axis(3);
        auto eye=XMVectorZero();
        for(int i:{0,1,3}) {
            auto row=current.r[i];
            eye=XMVectorSubtract(eye,XMVectorScale(XMVectorSetW(row,0),in.rows[i][3]/dot(row,row)));
        }
        float jump=XMVectorGetX(XMVector3Length(eye-XMLoadFloat3(&oldEye)));
        bool reset=!frame || in.reset || elapsed>240 || jump>180 || dot(prior.r[3],forward)<.82f;
        float q=dot(current.r[2],forward);
        float nearZ=std::max(.001f,(q*in.rows[3][3]-in.rows[2][3])/q);
        float farZ=q>1.f?nearZ*q/(q-1):100000.f;
        float dt=reset?16.67f:std::max(.1f,elapsed);
        vectors(in,reset?XMMatrixIdentity():prior*XMMatrixInverse(nullptr,current));
        previous=rows;
        XMStoreFloat3(&oldEye,eye);
        ++frame;
        ffxDispatchDescFrameGenerationPrepareV2 prep{{FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2}};
        prep.frameID=frame; prep.reset=reset; prep.commandList=in.list; prep.frameTimeDelta=dt;
        prep.renderSize={w,h}; prep.jitterOffset={in.jitterX,in.jitterY}; prep.motionVectorScale={1,1};
        prep.depth=ffxApiGetResourceDX12(z.Get());
        prep.motionVectors=ffxApiGetResourceDX12(velocity.Get());
        prep.cameraNear=nearZ; prep.cameraFar=farZ;
        prep.cameraFovAngleVertical=2*atanf(1.f/sqrtf(dot(current.r[1],current.r[1])));
        prep.viewSpaceToMetersFactor=.01f;
        auto store=[](float* out,XMVECTOR a){XMFLOAT3 v; XMStoreFloat3(&v,a); memcpy(out,&v,sizeof(v));};
        store(prep.cameraPosition,eye); store(prep.cameraRight,axis(0));
        store(prep.cameraUp,-axis(1)); store(prep.cameraForward,forward);
        bool ok;
        if(dlss) {
            NVSDK_NGX_D3D12_DLSS_Eval_Params eval{};
            eval.Feature.pInColor=in.color; eval.Feature.pInOutput=finalImage.tex.Get();
            eval.pInDepth=z.Get(); eval.pInMotionVectors=velocity.Get();
            eval.InJitterOffsetX=in.jitterX; eval.InJitterOffsetY=in.jitterY;
            eval.InRenderSubrectDimensions={w,h};
            eval.InReset=reset; eval.InMVScaleX=eval.InMVScaleY=1;
            eval.InFrameTimeDeltaInMsec=dt;
            auto result=NGX_D3D12_EVALUATE_DLSS_EXT(in.list,dlss,params,&eval);
            ok=NVSDK_NGX_SUCCEED(result);
            if(!ok) std::fprintf(stderr,"Mocida NGX evaluate %x\n",unsigned(result));
        } else {
            ffxDispatchDescUpscale eval{{FFX_API_DISPATCH_DESC_TYPE_UPSCALE}};
            eval.commandList=in.list;
            eval.color=ffxApiGetResourceDX12(in.color);
            eval.output=ffxApiGetResourceDX12(finalImage.tex.Get(),FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
            eval.depth=prep.depth; eval.motionVectors=prep.motionVectors;
            eval.renderSize={w,h}; eval.upscaleSize={W,H};
            eval.jitterOffset=prep.jitterOffset; eval.motionVectorScale=prep.motionVectorScale;
            eval.frameTimeDelta=dt; eval.preExposure=1; eval.reset=reset;
            eval.cameraNear=nearZ; eval.cameraFar=farZ;
            eval.cameraFovAngleVertical=prep.cameraFovAngleVertical;
            eval.viewSpaceToMetersFactor=.01f;
            auto err=fn.Dispatch(&fsr,&eval.header);
            ok=!err;
            if(!ok) std::fprintf(stderr,"Mocida FSR dispatch %u\n",err);
        }
        bool second=ok && generate && synthesize(in.list,prep);
        barrier(in.list,velocity.Get(),compute,uav);
        barrier(in.list,z.Get(),compute,uav);
        barrier(in.list,in.color,compute,D3D12_RESOURCE_STATE_RENDER_TARGET);
        if(!ok) return 0;
        finalImage.copy(in.list);
        if(second) mid.copy(in.list);
        if(frame==1) std::fprintf(stderr,"Mocida: %s dispatch OK\n",dlss?"DLSS":"FSR");
        return second?2:1;
    }
};
}

extern "C" __declspec(dllexport) bool MocidaTemporal1(TemporalAPI* api) {
    api->create=[](ID3D12Device* dev,const wchar_t* mode)->void* {
        try {
            auto ctx=std::make_unique<Context>();
            return ctx->init(dev,mode)?ctx.release():nullptr;
        } catch(...) { return nullptr; }
    };
    api->destroy=[](void* ctx){delete static_cast<Context*>(ctx);};
    api->dispatch=[](void* ptr,const TemporalInput* in) {
        try { return static_cast<Context*>(ptr)->dispatch(*in); }
        catch(...) { return 0; }
    };
    api->read=[](void* ptr,void* out,void* extra) {
        auto& ctx=*static_cast<Context*>(ptr);
        ctx.finalImage.read(out);
        if(extra) ctx.mid.read(extra);
    };
    return true;
}
