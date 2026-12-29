#include "backend.hpp"
#include <cmath>
#include <cstring>
#include <vector>
#include <cstdio>
#include <cfloat>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

using namespace mocida3d;
struct UINative3D {
    std::unique_ptr<Backend> driver;
    UINative3DBackend backend{};
    uint32_t mediaFrame = 0;
    float scale25D = 0;
    bool uploaded = false;
    bool identity = false, hasMapped = false, patch = false, campaign = false;
    Changes spans, shadowSpans;
    bool shadowHint=false, gpuMap=false;
    std::vector<float> residentCasters;
    float depthSize=0, basis[12]{};
    uint32_t vertexCount = 0, indexCount = 0;
    bool window = false;
};

static_assert(sizeof(UINative3DVertex) == sizeof(float) * 8, "packed xyz/rgb/uv required");
static thread_local char lastError[384]{};
static int fail(const char* detail) {
    std::snprintf(lastError, sizeof lastError, "%s", detail);
    return 0;
}
const char* UINative3D_Error() { return lastError; }
const char* UINative3D_Adapter(const UINative3D* scene) {
    return scene && scene->driver ? scene->driver->adapter.c_str() : "";
}
void UINative3D_Destroy(UINative3D* scene) { delete scene; }

int UINative3D_SupportsSampleCount(const UINative3D* scene, uint32_t count) {
    return scene && scene->driver && (count == 1 || count == 2 || count == 4) &&
        scene->driver->supportsSampleCount(count);
}

int UINative3D_SetSampleCount(UINative3D* scene, uint32_t count) {
    lastError[0] = 0;
    if (!UINative3D_SupportsSampleCount(scene, count)) return fail("Unsupported MSAA sample count");
    try {
        scene->driver->setSampleCount(count);
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

UINative3D* UINative3D_Create(UINative3DBackend backend) {
    lastError[0] = 0;
    try {
        auto scene = std::make_unique<UINative3D>();
        scene->backend = backend;
        switch (backend) {
#ifdef MOCIDA_HAS_D3D12
        case UI_NATIVE_3D_D3D12: scene->driver = createD3D12(); break;
#endif
#ifdef MOCIDA_HAS_VULKAN
        case UI_NATIVE_3D_VULKAN: scene->driver = createVulkan(); break;
#endif
#ifdef MOCIDA_HAS_METAL
        case UI_NATIVE_3D_METAL: scene->driver = createMetal(); break;
#endif
        default: fail("Requested experimental backend not compiled in"); return nullptr;
        }
        return scene.release();
    } catch (const std::exception& e) {
        fail(e.what());
        return nullptr;
    }
}

UINative3D* UINative3D_CreateForWindow(UINative3DBackend backend, UINative3DWindowKind kind,
                                     void* nativeWindow) {
    lastError[0] = 0;
    if (!nativeWindow) { fail("Missing native window"); return nullptr; }
    try {
        std::unique_ptr<UINative3D> scene;
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
        if (backend == UI_NATIVE_3D_VULKAN) {
            scene = std::make_unique<UINative3D>();
            scene->driver = createVulkanForWindow(kind, nativeWindow);
        } else
#endif
        {
            scene.reset(UINative3D_Create(backend));
            if (!scene) return nullptr;
            scene->driver->attachWindow(kind, nativeWindow);
        }
        scene->backend = backend;
        scene->window = true;
        return scene.release();
    } catch (const std::exception& e) {
        fail(e.what());
        return nullptr;
    }
}

static bool validExtent(uint32_t w, uint32_t h) {
    return w && h && w <= 8192 && h <= 8192 && uint64_t(w) * h <= 16777216;
}

static bool validArea(uint32_t w, uint32_t h, size_t bytes) {
    return validExtent(w, h) && size_t(w) * h * 4 <= bytes;
}

int UINative3D_SetShaderPass(UINative3D* scene, const char* vertex, const char* fragment) {
    lastError[0] = 0;
    if (!scene || !scene->driver || scene->uploaded || (!vertex && !fragment))
        return fail("ShaderPass must precede the first mesh upload");
    for (const char *src : {vertex, fragment})
        if (src && (!*src || std::strlen(src) > 65536)) return fail("Invalid shader length");
    try {
        scene->driver->shaderPass(vertex, fragment);
        return 1;
    } catch (const std::exception& e) { return fail(e.what()); }
}

int UINative3D_SetRigidRanges(UINative3D* scene,const UINative3DRigidRange* ranges,uint32_t n) {
    lastError[0]=0;
    if (!scene || !scene->driver || !scene->identity || !scene->hasMapped || scene->patch ||
        n>scene->vertexCount/3 || (n && !ranges))
        return fail("Rigid transforms require sequential geometry and mapped effects");
    uint32_t end=0;
    for (uint32_t i=0;i<n;++i) {
        const auto& r=ranges[i];
        if (!r.count || r.first%3 || r.count%3 || r.first<end || r.first>=scene->vertexCount ||
            r.count>scene->vertexCount-r.first || r.pose[3]!=1.f)
            return fail("Invalid rigid triangle span");
        for (float f:r.pose) if (!std::isfinite(f)) return fail("Non-finite rigid transform");
        for (int k=4;k<10;k+=2)
            if (std::abs(r.pose[k]*r.pose[k]+r.pose[k+1]*r.pose[k+1]-1.f)>.0001f)
                return fail("Invalid rigid rotation");
        end=r.first+r.count;
    }
    try { scene->driver->rigidRanges(ranges,n); return 1; }
    catch (const std::exception& e) { return fail(e.what()); }
}

int UINative3D_SetIndexedPose(UINative3D* scene,uint32_t first,uint32_t count,const uint32_t* data,uint32_t points) {
    lastError[0]=0;
    if (!scene || !scene->driver || !scene->identity || !scene->hasMapped || scene->patch ||
        !data || !count || count%3 || first%3 || first>=scene->vertexCount ||
        count>scene->vertexCount-first || !points || points>UI_NATIVE_3D_MAX_VERTICES)
        return fail("Invalid indexed pose span");
    for (uint32_t i=0;i<count;++i)
        if (data[i]>=points) return fail("Invalid pose index");
    for (uint32_t i=0;i<points;++i) {
        float p[6];
        std::memcpy(p,data+count+i*6,sizeof(p));
        for (float f:p) if (!std::isfinite(f)) return fail("Invalid pose attribute");
        for (int j=3;j<6;++j) if (p[j]<0 || p[j]>1) return fail("Invalid pose normal");
    }
    try { scene->driver->indexedPose(first,count,data,points); return 1; }
    catch (const std::exception& e) { return fail(e.what()); }
}

int UINative3D_SetOpaqueOrder(UINative3D* scene,const uint32_t* pairs,uint32_t n) {
    lastError[0]=0;
    if (!scene || !scene->driver || !scene->identity || !scene->hasMapped || scene->patch ||
        n>scene->vertexCount/3 || (n && !pairs))
        return fail("Opaque order requires a sequential mesh and mapped effects");
    try { scene->driver->opaqueOrder(pairs,n); return 1; }
    catch (const std::exception& e) { return fail(e.what()); }
}

int UINative3D_SetMaterialPasses(UINative3D* scene, uint32_t count,
                                  const UINative3DMaterialPass* passes) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !scene->uploaded || count > 4096 || (count && !passes))
        return fail("Missing material pass data or uploaded scene");
    uint32_t end = 0;
    for (uint32_t i=0; i<count; ++i) {
        const auto& pass = passes[i];
        if (pass.first < end || pass.first % 3 || !pass.count || pass.count % 3 ||
            pass.first > scene->indexCount || pass.count > scene->indexCount - pass.first ||
            (!pass.vertex && !pass.fragment)) return fail("Invalid material pass range");
        end = pass.first + pass.count;
        for (const char *src : {pass.vertex, pass.fragment})
            if (src && (!*src || std::strlen(src)>65536)) return fail("Invalid material shader length");
    }
    try { scene->driver->materialPasses(count,passes); return 1; }
    catch (const std::exception& e) { return fail(e.what()); }
}

int UINative3D_SetPostChain(UINative3D* scene, uint32_t count, const float* params, const char* const* sources) {
    if (!scene || !scene->driver || !count || count>64 || !params || !sources) return fail("Invalid post chain");
    for(uint32_t i=0;i<count;i++) {
        if(sources[i] && (!*sources[i] || std::strlen(sources[i])>65536)) return fail("Invalid post fragment");
        for(uint32_t k=0;k<12;k++) if(!std::isfinite(params[i*12+k])) return fail("Non-finite post parameter");
    }
    try { scene->driver->postChain(count,params,sources);return 1; }
    catch(const std::exception& e){return fail(e.what());}
}

int UINative3D_SetEffects(UINative3D* scene, const float *data, const float *material,
                          uint32_t count, uint32_t opaque, const float *tree, uint32_t rows) {
    if (!material || !count || count>UI_NATIVE_3D_MAX_VERTICES) return fail("Invalid material stream");
    try {
        std::vector<float> mapped(count*12,0.f);
        for(uint32_t i=0;i<count;i++) std::memcpy(mapped.data()+12*i,material+4*i,4*sizeof(float));
        return UINative3D_SetMappedEffects(scene,data,mapped.data(),count,opaque,tree,rows);
    } catch(const std::exception& e){return fail(e.what());}
}

// Keep validation on the CPU boundary. The campaign's triangle lists
// contain millions of vertices but only a small subset typically changes.
static bool validVertices(const UINative3DVertex* v, uint32_t count) {
#if defined(_M_X64) || defined(__SSE2__)
    const __m128 absolute = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    for (uint32_t i=0;i<count;++i) {
        const auto a = _mm_and_ps(_mm_loadu_ps(&v[i].x),absolute);
        const auto b = _mm_and_ps(_mm_loadu_ps(&v[i].g),absolute);
        const auto limit = _mm_set1_ps(FLT_MAX);
        if (_mm_movemask_ps(_mm_and_ps(_mm_cmple_ps(a,limit),_mm_cmple_ps(b,limit))) != 15)
            return false;
    }
#else
    for (uint32_t i=0;i<count;++i) {
        const auto& p=v[i];
        for (float f : {p.x,p.y,p.z,p.r,p.g,p.b,p.u,p.v})
            if (!std::isfinite(f)) return false;
    }
#endif
    return true;
}

static bool validMaterial(const float* src, uint32_t count, bool campaign) {
    // A tag is constant across each surface. Always validate every other lane.
    float lastTag = 0.f;
    for (uint32_t i=0;i<count;++i,src+=12) {
#if defined(_M_X64) || defined(__SSE2__)
        auto bounded=[](__m128 p) {
            return _mm_and_ps(_mm_cmpge_ps(p,_mm_setzero_ps()),_mm_cmple_ps(p,_mm_set1_ps(1.f)));
        };
        auto x=bounded(_mm_loadu_ps(src));
        auto y=bounded(_mm_loadu_ps(src+4));
        auto z=bounded(_mm_loadu_ps(src+8));
        if (_mm_movemask_ps(_mm_and_ps(x,_mm_and_ps(y,z)))==15) continue;
        if ((!campaign && src[1]!=-901 && src[1]!=-902) || _mm_movemask_ps(x)!=13 || _mm_movemask_ps(_mm_and_ps(y,z))!=15)
            return false;
#else
        for (unsigned j=0;j<12;++j) {
            if (j!=1 && !(src[j]>=0 && src[j]<=1)) return false;
        }
        if (src[1]>=0 && src[1]<=1) continue;
        if (!campaign && src[1]!=-901 && src[1]!=-902) return false;
#endif
        // The campaign uses the cutoff slot for OBJ surface/animated character tags.
        const float tag=-src[1];
        if (tag==lastTag) continue;
        lastTag=tag;
        const bool vehicle=(tag>=740 && tag<=749 && tag==std::floor(tag)) ||
            tag==734 || tag==738 || tag==1560 || tag==1562 || tag==1564 ||
            tag==1566 || tag==1568 || tag==1574 || tag==1575;
        if (!(tag==901 || tag==902 || tag==903 || tag==2200 || tag==2201 || tag==2202 || tag==2210 || tag==2211 || tag==2212 || (tag>=1210 && tag<=1217 && tag==std::floor(tag)) || vehicle || tag==101 || tag==123 || tag==124 || tag==333 || tag==334 || tag==335 || tag==336 || tag==337 || tag==904 || tag==387 || tag==393 ||
              tag==654 || tag==655 || tag==656 || tag==658 || tag==694 || tag==695))
            return false;
    }
    return true;
}

int UINative3D_SetAtmosphere(UINative3D* scene,const float* options,const float* map,uint32_t pixels) {
    lastError[0]=0;
    if(!scene || !scene->driver || scene->backend!=UI_NATIVE_3D_D3D12 || !options ||
       (map ? pixels!=512*256 : pixels!=0))return fail("Invalid atmosphere");
    for(int i=0;i<8;i++) if(!std::isfinite(options[i]) || std::abs(options[i])>64)
        return fail("Invalid atmospheric parameter");
    for(uint32_t i=0;i<pixels*4;i++) if(!(map[i]>=0.f && map[i]<=65504.f))
        return fail("Invalid radiance");
    try { scene->driver->atmosphere(options,map);return 1; }
    catch(const std::exception& e){return fail(e.what());}
}

int UINative3D_SetReflectionPlane(UINative3D* scene,const float* plane) {
    lastError[0]=0;
    if(!scene || !scene->driver || scene->backend!=UI_NATIVE_3D_D3D12)
        return fail("Planar reflection requires D3D12");
    if(plane) {
        const float n=plane[0]*plane[0]+plane[1]*plane[1]+plane[2]*plane[2];
        if(!(n>.999f && n<1.001f) || !std::isfinite(plane[3]))return fail("Invalid reflection plane");
    }
    for(int i=0;i<4;++i)scene->driver->reflectionPlane[i]=plane?plane[i]:0;
    return 1;
}

int UINative3D_SetGpuShadow(UINative3D* scene,const float* xyz,uint32_t triangles) {
    lastError[0]=0;
    if (!scene || !scene->driver || !scene->identity)
        return fail("Device shadow maps require a D3D12 sequential mesh");
    scene->gpuMap=scene->shadowHint=false;
    if (triangles>500000 || (triangles && !xyz)) return fail("Invalid caster triangle stream");
    const uint32_t count=triangles*9;
    // Reuse the independent D3D12 caster stream only after an exact match.
    // Light projection and visible geometry still render a fresh map each frame.
    auto& cached=scene->residentCasters;
    if (count && cached.size()==count && std::memcmp(xyz,cached.data(),count*sizeof(float))==0) {
        scene->gpuMap=true;
        return 1;
    }
    uint32_t i=0;
#if defined(_M_X64) || defined(__SSE2__)
    const __m128 absMask=_mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const __m128 limit=_mm_set1_ps(FLT_MAX);
    for (;i+4<=count;i+=4) {
        const auto values=_mm_and_ps(_mm_loadu_ps(xyz+i),absMask);
        if (_mm_movemask_ps(_mm_cmple_ps(values,limit))!=15) return fail("Invalid caster position");
    }
#endif
    for (;i<count;++i) if (!std::isfinite(xyz[i])) return fail("Invalid caster position");
    try {
        cached.clear();
        scene->driver->gpuShadow(xyz,triangles);
        if (triangles>=16384) cached.assign(xyz,xyz+count);
        scene->gpuMap=true;
        return 1;
    } catch (const std::exception& e) { return fail(e.what()); }
}

int UINative3D_SetShadowRanges(UINative3D* scene,const uint32_t* pairs,uint32_t n) {
    lastError[0]=0;
    if (!scene || !scene->driver || scene->backend!=UI_NATIVE_3D_D3D12 || !scene->uploaded)
        return fail("Shadow range updates require an uploaded D3D12 scene");
    scene->gpuMap=scene->shadowHint=false;
    constexpr uint32_t limit=4+2048*2048/4;
    if (n>limit-4 || (n && !pairs)) return fail("Invalid depth range count");
    try {
        auto& spans=scene->shadowSpans;
        spans.clear();
        spans.push_back({0,4}); // projection and filter always refreshed
        uint32_t end=4;
        for (uint32_t i=0;i<n;++i) {
            const auto first=pairs[i*2], count=pairs[i*2+1];
            if (first<end || first>=limit || !count || count>limit-first)
                return fail("Invalid depth range");
            if (first==end) spans.back().count+=count;
            else spans.push_back({first,count});
            end=first+count;
        }
        scene->shadowHint=true;
        return 1;
    } catch (const std::exception& e) {return fail(e.what());}
}

int UINative3D_SetMappedEffects(UINative3D* scene, const float *data, const float *material,
                          uint32_t count, uint32_t opaque, const float *tree, uint32_t rows) {
    lastError[0] = 0;
    bool usePatch=scene && scene->shadowHint;
    const bool gpuMap=scene && scene->gpuMap;
    if (scene) scene->gpuMap=scene->shadowHint=false;
    if (!scene || !scene->driver || !scene->uploaded || !data || !material ||
        count != scene->vertexCount || opaque > scene->indexCount || opaque % 3 ||
        !tree || !rows || rows>1054000 || data[3]<0 || data[3]>8) return fail("Invalid effects packet");
    for (unsigned i=0;i<120;++i)
        if (!std::isfinite(data[i])) return fail("Invalid effects parameter");
    const bool campaign=data[119]<0 && scene->backend==UI_NATIVE_3D_D3D12;
    if (scene->patch) {
        if (campaign!=scene->campaign) return fail("Surface tag mode changed during incremental upload");
        for (auto span:scene->spans)
            if (!validMaterial(material+12*span.first,span.count,campaign))
                return fail("Invalid material coefficient");
    } else if (!validMaterial(material,count,campaign)) return fail("Invalid material coefficient");
    // A negative row count tag selects the orthographic depth map packet.
    // Four float4 rows describe the light transform + filter, followed by packed depth.
    const bool map = data[116]<0;
    if (gpuMap && !map) return fail("Device shadow map requires a directional projection");
    if (map) {
        if (scene->backend!=UI_NATIVE_3D_D3D12) return fail("Shadow maps require D3D12");
        // The built-in PCF shader uses the first light only. Reject maps
        // paired with point/spot/directionless lights or an empty light list.
        if (data[3]<1 || std::floor(data[3])!=data[3] || data[19]!=0 || data[27]!=0 ||
            (std::abs(data[24])+std::abs(data[25])+std::abs(data[26]))<1e-6f)
            return fail("Shadow map requires the first directional light");
        const float size=-data[116];
        if (!(size==256 || size==512 || size==1024 || size==2048) ||
            rows<4+(gpuMap?0:uint32_t(size*size)/4) || data[117]!=0)
            return fail("Invalid shadow map dimensions");
        for (unsigned i=0;i<16;++i) if(!std::isfinite(tree[i])) return fail("Invalid shadow map basis");
        if (tree[12]<0 || tree[12]>.02f || tree[13]<0 || tree[13]>3 || std::floor(tree[13])!=tree[13] || tree[14]<0 || tree[14]>1)
            return fail("Invalid shadow map parameters");
        // Optional city reflection proxies follow the packed depth samples.
        const uint32_t start=4+(gpuMap?0:uint32_t(size*size)/4);
        const bool hierarchy=tree[15]<0;
        const float length=std::abs(tree[15]);
        if(length>(hierarchy?479:240) || std::floor(length)!=length) return fail("Invalid reflection count");
        const uint32_t count=uint32_t(length), records=start+count*2;
        if (rows<records || rows-records>(hierarchy?4096u:0u)) return fail("Invalid reflection payload");
        for(uint32_t i=start*4;i<rows*4;++i)
            if(!std::isfinite(tree[i])) return fail("Invalid reflection proxy");
        for (uint32_t j=0;j<count;++j) {
            const float* box=tree+4*(start+2*j);
            if(box[0]>box[4] || box[1]>box[5] || box[2]>box[6] ||
               box[7]<0 || box[7]>(hierarchy?8193:1) || std::floor(box[7])!=box[7])
                return fail("Invalid reflection bounds");
            if (hierarchy && box[3]==0) {
                if (box[7]<=j || box[7]>count) return fail("Invalid reflection branch");
                continue;
            }
            const uint32_t facade=uint32_t(box[7])>>1;
            if (!facade) continue;
            if (facade+3>rows-records) return fail("Invalid reflection facade");
            for (unsigned face=0;face<4;++face) {
                const float* span=tree+4*(records+facade-1+face);
                if (span[0]<0 || span[1]<span[0] || span[1]>rows-records || span[1]-span[0]>128 ||
                    std::floor(span[0])!=span[0] || std::floor(span[1])!=span[1])
                    return fail("Invalid reflection windows");
            }
        }
    } else if (rows>196605 || (rows==1 && data[116]!=0) || (rows!=1 && (rows%3 || data[116]!=float(rows))) ||
        data[117]<0 || data[117]>255) return fail("Invalid shadow buffer");
    for (uint32_t i=0; !map && i+2<rows; i+=3) {
        float escape=tree[4*i+3];
        if (!(escape>=-1 && escape<0) && !(escape>=float(i+3) && escape<=float(rows) &&
            float(uint32_t(escape))==escape && uint32_t(escape)%3==0)) return fail("Invalid shadow tree");
    }
    try {
        const Changes* shadow=nullptr;
        if (map && usePatch && scene->depthSize==data[116] &&
            !std::memcmp(scene->basis,tree,sizeof scene->basis)) {
            const uint32_t end=4+uint32_t(data[116]*data[116])/4;
            auto& spans=scene->shadowSpans;
            if (spans.back().first+spans.back().count<=end) {
                if (rows>end) spans.push_back({end,rows-end});
                shadow=&spans;
            }
        }
        scene->depthSize=0;
        scene->driver->effects(data,material,count,opaque,tree,rows,scene->patch?&scene->spans:nullptr,shadow,gpuMap);
        if (map && !gpuMap) {
            scene->depthSize=data[116];
            std::memcpy(scene->basis,tree,sizeof scene->basis);
        }
        scene->hasMapped=true;
        scene->campaign=campaign;
        scene->patch=false;
        return 1;
    } catch (const std::exception& e) {return fail(e.what());}
}

static int uploadMesh(UINative3D* scene, const UINative3DMesh* mesh, bool update) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !mesh || !mesh->vertices || !mesh->indices ||
        !mesh->vertexCount || mesh->vertexCount > UI_NATIVE_3D_MAX_VERTICES ||
        !mesh->indexCount || mesh->indexCount > UI_NATIVE_3D_MAX_INDICES || mesh->indexCount % 3)
        return fail("Invalid indexed triangle list");
    bool identity = scene->backend==UI_NATIVE_3D_D3D12 && mesh->indexCount==mesh->vertexCount;
    for (uint32_t i=0;i<mesh->indexCount;++i) {
        if (mesh->indices[i]>=mesh->vertexCount) return fail("Index outside mesh");
        identity &= mesh->indices[i]==i;
    }
    if (!validVertices(mesh->vertices,mesh->vertexCount)) return fail("Non-finite vertex attribute");
    UINative3DMesh input = *mesh;
    // D3D12 uses an implicit sequential stream rather than uploading its indices.
    if (identity) input.indices=nullptr;
    const uint8_t white[4] = {255, 255, 255, 255};
    if (!input.rgba) {
        if (input.texWidth || input.texHeight || input.texBytes)
            return fail("Missing albedo bytes");
        input.rgba = white;
        input.texWidth = input.texHeight = 1;
        input.texBytes = 4;
    }
    if (!validArea(input.texWidth, input.texHeight, input.texBytes))
        return fail("Invalid albedo dimensions or truncated data");
    try {
        if (update) {
            if (!scene->uploaded) return fail("Geometry update requires an uploaded mesh");
            scene->driver->updateGeometry(input);
        } else scene->driver->upload(input);
        scene->gpuMap=scene->shadowHint=false;
        scene->identity=identity;
        scene->patch=scene->hasMapped=false;
        scene->vertexCount = mesh->vertexCount;
        scene->indexCount = mesh->indexCount;
        scene->uploaded = true;
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

int UINative3D_Upload(UINative3D* scene, const UINative3DMesh* mesh) {
    return uploadMesh(scene, mesh, false);
}

int UINative3D_UpdateGeometry(UINative3D* scene, const UINative3DMesh* mesh) {
    return uploadMesh(scene, mesh, true);
}

int UINative3D_UpdateTexture(UINative3D* scene,const UINative3DMesh* src,const uint32_t* boxes,uint32_t n) {
    lastError[0]=0;
    if (!scene || !scene->driver || !scene->uploaded || scene->backend!=UI_NATIVE_3D_D3D12 ||
        !src || !src->rgba || !validArea(src->texWidth,src->texHeight,src->texBytes) ||
        !boxes || !n || n>65536) return fail("Invalid atlas update");
    for(uint32_t j=0;j<n;++j){
        const auto *b=boxes+4*j;
        if(!b[2] || !b[3] || b[0]>=src->texWidth || b[1]>=src->texHeight ||
           b[2]>src->texWidth-b[0] || b[3]>src->texHeight-b[1]) return fail("Atlas update outside image");
    }
    try {
        if(!scene->driver->updateTexture(*src,boxes,n))return fail("Atlas dimensions changed");
        return 1;
    } catch (const std::exception& e) {return fail(e.what());}
}

int UINative3D_UpdateRanges(UINative3D* scene,const UINative3DMesh* mesh,const uint32_t* pairs,uint32_t n) {
    lastError[0]=0;
    if (!scene || !scene->driver || !scene->identity || !scene->hasMapped || scene->patch ||
        !mesh || !mesh->vertices || !mesh->vertexCount || mesh->vertexCount>UI_NATIVE_3D_MAX_VERTICES ||
        mesh->vertexCount!=mesh->indexCount || mesh->vertexCount%3 || n>mesh->vertexCount/3 || (n && !pairs))
        return fail("Invalid incremental triangle list");
    uint32_t end=0, initialized=scene->vertexCount;
    try {
        auto& spans=scene->spans;
        spans.clear();
        for (uint32_t i=0;i<n;++i) {
            const auto first=pairs[i*2], count=pairs[i*2+1];
            if (first<end || first>initialized || first%3 || !count || count%3 ||
                first>mesh->vertexCount || count>mesh->vertexCount-first)
                return fail("Invalid update range");
            if (!validVertices(mesh->vertices+first,count)) return fail("Non-finite vertex attribute");
            if (first==end && !spans.empty()) spans.back().count+=count;
            else spans.push_back({first,count});
            end=first+count;
            if (end>initialized) initialized=end;
        }
        if (initialized<mesh->vertexCount) return fail("Incomplete geometry extension");
        scene->driver->updateRanges(*mesh,spans);
        scene->vertexCount=scene->indexCount=mesh->vertexCount;
        scene->gpuMap=scene->shadowHint=false;
        scene->patch=true;
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

int UINative3D_Set25DScale(UINative3D* scene, float scale) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !std::isfinite(scale) || scale < 0)
        return fail("Invalid 2.5D scale");
    scene->scale25D = scale;
    return 1;
}

static bool project(float scale25D, const UINative3DCamera& c, uint32_t width, uint32_t height,
                    const uint8_t clear[4], Frame& frame) {
    if (!(c.verticalFov > 1 && c.verticalFov < 179 && c.nearZ > 0 &&
          c.farZ > c.nearZ && std::isfinite(c.farZ))) return fail("Invalid frustum");

    // Use the FPS camera sign conventions from UIScene3D_Render. Hand
    // homogeneous coordinates to the GPU so near clipping and textures remain
    // perspective-correct, including triangles crossing the near plane.
    constexpr float radians = 0.01745329252f;
    const float cy = std::cos(c.yaw * radians), sy = std::sin(c.yaw * radians);
    const float cp = std::cos(c.pitch * radians), sp = std::sin(c.pitch * radians);
    const float fy = 1.f / std::tan(0.5f * c.verticalFov * radians);
    const float fx = fy * float(height) / float(width);
    const float q = c.farZ / (c.farZ - c.nearZ);
    frame.width = width;
    frame.height = height;
    for (unsigned i = 0; i < 4; ++i) frame.clear[i] = clear[i] / 255.f;
    auto row = [&](int n, float x, float y, float z, float bias) {
        float* dest = frame.rows[n];
        dest[0] = x; dest[1] = y; dest[2] = z;
        dest[3] = bias - x * c.x - y * c.y - z * c.z;
    };
    if (scale25D > 0) {
        // UIScene3D_Render projects the rotated point as (x, y + 0.35*z).
        // A constant w keeps its apparent size independent of depth.
        const float sx = 2.f * scale25D / float(width);
        const float syScreen = 2.f * scale25D / float(height);
        const float zToY = 0.35f * cp - sp;
        const float depth = 0.5f / c.farZ;
        row(0, cy * sx, 0, sy * sx, 0);
        row(1, -sy * zToY * syScreen, (cp + 0.35f * sp) * syScreen, cy * zToY * syScreen, 0);
        row(2, sy * cp * depth, -sp * depth, -cy * cp * depth, 0.5f);
        row(3, 0, 0, 0, 1);
    } else {
        row(0, cy * fx, 0, sy * fx, 0);
        row(1, sy * sp * fy, cp * fy, -cy * sp * fy, 0);
        row(2, sy * cp * q, -sp * q, -cy * cp * q, -c.nearZ * q);
        row(3, sy * cp, -sp, -cy * cp, 0);
    }
    for (const auto& vector : frame.rows)
        for (float x : vector) if (!std::isfinite(x)) return fail("Non-finite camera");
    return true;
}

void UINative3D_SetMediaFrame(UINative3D* scene, uint32_t frame) {
    if (scene) scene->mediaFrame=frame;
}

int UINative3D_Render(UINative3D* scene, const UINative3DCamera* camera,
                      uint32_t width, uint32_t height, const uint8_t clear[4],
                      uint8_t* rgba, size_t outputBytes) {
    lastError[0] = 0;
    if (!scene || !scene->driver || scene->window || !scene->uploaded || scene->patch || !camera || !clear || !rgba ||
        !validArea(width, height, outputBytes)) return fail("Missing mesh or invalid offscreen target");
    Frame frame{};
    frame.mediaFrame=scene->mediaFrame;
    if (!project(scene->scale25D, *camera, width, height, clear, frame)) return 0;
    try {
        scene->driver->draw(frame, rgba);
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

UINative3DPresentResult UINative3D_Present(UINative3D* scene, const UINative3DCamera* camera,
                                         uint32_t width, uint32_t height, const uint8_t clear[4]) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !scene->window || !scene->uploaded || scene->patch || !camera || !clear) {
        fail("Missing mesh or invalid window target");
        return UI_NATIVE_3D_PRESENT_ERROR;
    }
    if (!width || !height) return UI_NATIVE_3D_PRESENT_SKIPPED;
    if (!validExtent(width, height)) {
        fail("Invalid window extent");
        return UI_NATIVE_3D_PRESENT_ERROR;
    }
    Frame frame{};
    frame.mediaFrame=scene->mediaFrame;
    if (!project(scene->scale25D, *camera, width, height, clear, frame)) return UI_NATIVE_3D_PRESENT_ERROR;
    try {
        return scene->driver->present(frame) ? UI_NATIVE_3D_PRESENT_SUBMITTED : UI_NATIVE_3D_PRESENT_SKIPPED;
    } catch (const std::exception& e) {
        scene->driver.reset();
        fail(e.what());
        return UI_NATIVE_3D_PRESENT_ERROR;
    }
}
