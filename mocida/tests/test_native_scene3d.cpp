#include <limits>
#include <algorithm>
#include "native_scene3d_fixture.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace mocida3d_test;
using Bytes = std::vector<uint8_t>;
using Context = std::unique_ptr<UINative3D, decltype(&UINative3D_Destroy)>;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "Failed at line %d: %s [%s]\n", __LINE__, #expr, UINative3D_Error()); \
    throw std::runtime_error("native 3D regression"); \
} } while (0)

const char* backendName(UINative3DBackend backend) {
    switch (backend) {
    case UI_NATIVE_3D_D3D12: return "D3D12";
    case UI_NATIVE_3D_VULKAN: return "Vulkan";
    case UI_NATIVE_3D_METAL: return "Metal";
    }
    return "Unknown";
}

struct NoMetalDevice {};

Context makeContext(UINative3DBackend backend) {
    Context scene(UINative3D_Create(backend), UINative3D_Destroy);
    if (!scene && backend == UI_NATIVE_3D_METAL &&
        !std::strcmp(UINative3D_Error(), "Metal: no system default device")) throw NoMetalDevice{};
    CHECK(scene);
    return scene;
}

void benchmark(UINative3DBackend backend, const char* sampleArg) {
    using Clock = std::chrono::steady_clock;
    auto scene = makeContext(backend);
    uint32_t samples = 1;
    if (sampleArg && std::strcmp(sampleArg, "1")) {
        if (!std::strcmp(sampleArg, "2")) samples = 2;
        else if (!std::strcmp(sampleArg, "4")) samples = 4;
        else throw std::runtime_error("Benchmark sample count must be 1, 2 or 4");
    }
    CHECK(UINative3D_SetSampleCount(scene.get(), samples));
    auto cube = cubeFixture();
    auto mesh = cube.view();
    CHECK(UINative3D_Upload(scene.get(), &mesh));
    constexpr uint32_t w = 1280, h = 720;
    Bytes pixels(w*h*4);
    std::printf("%s: %s, %ux%u, %ux, synchronous RGBA8\n", backendName(backend),
                UINative3D_Adapter(scene.get()), w, h, samples);
    for (bool moving : {false, true}) {
        constexpr size_t frames = 240, warmup = 24;
        auto eye = cubeEye;
        std::array<double, frames> ms{};
        for (size_t i = 0; i < frames + warmup; ++i) {
            if (moving) eye.yaw = -31.f + float(i % 120) * .025f;
            auto start = Clock::now();
            CHECK(UINative3D_Render(scene.get(), &eye, w, h, sky, pixels.data(), pixels.size()));
            auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            if (i >= warmup) ms[i-warmup] = elapsed;
        }
        CHECK(pixels[(h/2*w+w/2)*4+2] != 0);
        std::sort(ms.begin(), ms.end());
        std::printf("%s n=%zu p50_ms=%.4f p95_ms=%.4f\n", moving ? "moving" : "unchanged",
                    frames, ms[frames/2], ms[frames*95/100]);
    }
}

Bytes draw(UINative3D* scene, UINative3DCamera camera, uint32_t w = 480, uint32_t h = 300,
           const uint8_t* clear = sky) {
    Bytes pixels(w * h * 4 + 16, 0xcc);
    CHECK(UINative3D_Render(scene, &camera, w, h, clear, pixels.data(), pixels.size() - 16));
    for (size_t i = pixels.size() - 16; i < pixels.size(); ++i) CHECK(pixels[i] == 0xcc);
    pixels.resize(pixels.size() - 16);
    return pixels;
}

unsigned countChanged(const Bytes& pixels) {
    unsigned count = 0;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        if (std::memcmp(pixels.data() + i, sky, 4)) ++count;
    }
    return count;
}

void save(const char* path, const Bytes& pixels, int w, int h) {
    std::FILE* f = std::fopen(path, "wb");
    CHECK(f != nullptr);
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    bool valid = true;
    for (size_t i = 0; i < pixels.size() && valid; i += 4)
        valid = std::fwrite(pixels.data() + i, 1, 3, f) == 3;
    CHECK(std::fclose(f) == 0);
    CHECK(valid);
}

size_t countCoverage(const Bytes& pixels) {
    size_t count = 0;
    for (size_t i = 3; i < pixels.size(); i += 4)
        count += pixels[i] > 0 && pixels[i] < 255;
    return count;
}

std::array<Bytes, 5> exerciseAA(UINative3DBackend backend, const char* path) {
    auto ctx = makeContext(backend);
    auto* gpu = ctx.get();
    const uint8_t clear[] = {16,25,41,0};
    const uint8_t otherClear[] = {10,20,30,0};
    auto eye = cubeEye;
    auto cube = cubeFixture();
    auto mesh = cube.texturedView();
    CHECK(UINative3D_Upload(gpu, &mesh));
    CHECK(UINative3D_SupportsSampleCount(gpu, 1));
    CHECK(!UINative3D_SupportsSampleCount(gpu, 0));
    CHECK(!UINative3D_SupportsSampleCount(gpu, 3));
    CHECK(!UINative3D_SupportsSampleCount(gpu, 8));
    std::array<Bytes, 5> outputs;
    outputs[1] = draw(gpu, eye, 480, 300, clear);
    CHECK(!countCoverage(outputs[1])); // No resolved subpixel alpha at 1x.
    CHECK(!UINative3D_SetSampleCount(gpu, 3));
    CHECK(outputs[1] == draw(gpu, eye, 480, 300, clear));
    unsigned highest = 1;
    for (unsigned samples : {2u, 4u}) {
        if (!UINative3D_SupportsSampleCount(gpu, samples)) {
            CHECK(!UINative3D_SetSampleCount(gpu, samples));
            continue;
        }
        highest = samples;
        CHECK(UINative3D_SetSampleCount(gpu, samples));
        CHECK(UINative3D_SetSampleCount(gpu, samples)); // idempotent
        auto& image = outputs[samples];
        image = draw(gpu, eye, 480, 300, clear);
        const auto coverage = countCoverage(image);
        std::printf("%s / %s MSAA %ux: %zu partially covered silhouette pixels\n",
                    backendName(backend), UINative3D_Adapter(gpu), samples, coverage);
        CHECK(coverage > 150); // Slanted textured cuboid + floor, not an edge-free square.
        CHECK(image == draw(gpu, eye, 480, 300, clear));
        CHECK(countCoverage(draw(gpu, eye, 317, 199, clear)) > 80);
        CHECK(image == draw(gpu, eye, 480, 300, clear));
        auto recolored = draw(gpu, eye, 480, 300, otherClear);
        CHECK(std::memcmp(recolored.data(), otherClear, 4) == 0);
        CHECK(image != recolored && image == draw(gpu, eye, 480, 300, clear));
        auto moved = eye;
        moved.x += 10;
        CHECK(image != draw(gpu, moved, 480, 300, clear));
        CHECK(image == draw(gpu, eye, 480, 300, clear));
        const auto inside = (150 * 480 + 240) * 4;
        CHECK(image[inside+3] == 255 && outputs[1][inside+3] == 255);
        for (int c = 0; c < 3; ++c)
            CHECK(std::abs(int(image[inside+c])-int(outputs[1][inside+c])) <= 2);
    }
    if (std::getenv("MOCIDA_REQUIRE_MSAA")) CHECK(highest > 1);
    if (highest == 1) std::printf("Device supports no optional MSAA counts; tested 1x fallback\n");
    if (path) {
        save(path, outputs[highest], 480, 300);
        const std::string baseline = std::string(path) + ".1x.ppm";
        save(baseline.c_str(), outputs[1], 480, 300);
    }

    CHECK(UINative3D_SetSampleCount(gpu, 1));
    CHECK(outputs[1] == draw(gpu, eye, 480, 300, clear));
    mesh.rgba = nullptr;
    mesh.texWidth = mesh.texHeight = mesh.texBytes = 0;
    CHECK(UINative3D_Upload(gpu, &mesh));
    CHECK(outputs[1] != draw(gpu, eye, 480, 300, clear)); // texture upload invalidates
    return outputs;
}

void exerciseRanges(UINative3D* gpu) {
    auto source=cubeFixture();
    Mesh mesh;
    for (auto id:source.indices) {
        mesh.indices.push_back(uint32_t(mesh.vertices.size()));
        mesh.vertices.push_back(source.vertices[id]);
    }
    auto input=mesh.texturedView();
    std::vector<float> material(input.vertexCount*12,0.f);
    for (size_t i=0;i<material.size();i+=12) material[i]=1;
    float fx[120]={1,1,1}, tree[4]{};
    auto commit=[&] {
        return UINative3D_SetMappedEffects(gpu,fx,material.data(),input.vertexCount,input.indexCount,tree,1);
    };
    // Non-identity inputs must first establish a fresh sequential list.
    CHECK(!UINative3D_UpdateRanges(gpu,&input,nullptr,0));
    CHECK(UINative3D_Upload(gpu,&input));
    CHECK(commit());
    auto original=draw(gpu,cubeEye);
    CHECK(countChanged(original)>30000);
    {
        UINative3DRigidRange pose{0,input.vertexCount,{80,0,0,1,0,1,0,1,0,1}};
        CHECK(UINative3D_SetRigidRanges(gpu,&pose,1));
        auto moved=draw(gpu,cubeEye);
        CHECK(moved!=original);
        pose.first=1;
        CHECK(!UINative3D_SetRigidRanges(gpu,&pose,1));
        pose.first=0;
        pose.pose[4]=1;
        CHECK(!UINative3D_SetRigidRanges(gpu,&pose,1));
        CHECK(draw(gpu,cubeEye)==moved);
        CHECK(UINative3D_SetRigidRanges(gpu,nullptr,0));
        CHECK(draw(gpu,cubeEye)==original);
        const auto n=input.vertexCount;
        std::vector<uint32_t> packet(n*7);
        for (uint32_t i=0;i<n;++i) {
            const auto& v=mesh.vertices[i];
            packet[i]=n-1-i;
            float p[]={v.x+80.f,v.y,v.z,0.f,.5f,1.f};
            std::memcpy(packet.data()+n+6*packet[i],p,sizeof(p));
        }
        CHECK(!UINative3D_SetIndexedPose(gpu,0,n,packet.data(),n-1));
        CHECK(!UINative3D_SetIndexedPose(gpu,1,n-3,packet.data(),n));
        CHECK(UINative3D_SetIndexedPose(gpu,0,n,packet.data(),n));
        CHECK(draw(gpu,cubeEye)==moved);
        CHECK(!UINative3D_SetIndexedPose(gpu,0,n,packet.data(),n));
        CHECK(commit());
        CHECK(draw(gpu,cubeEye)==original);
        // Attribute fetch must stay local to an overlay following other
        // triangles, including draws split by the logical opaque order.
        const auto offset=n/2/3*3;
        pose.first=offset;
        pose.count=n-offset;
        pose.pose[4]=0;
        CHECK(UINative3D_SetRigidRanges(gpu,&pose,1));
        const auto partial=draw(gpu,cubeEye);
        CHECK(UINative3D_SetRigidRanges(gpu,nullptr,0));
        CHECK(UINative3D_SetIndexedPose(gpu,offset,n-offset,packet.data()+offset,n));
        CHECK(draw(gpu,cubeEye)==partial);
        const uint32_t order[]={offset,3,0,offset,offset+3,n-offset-3};
        CHECK(UINative3D_SetOpaqueOrder(gpu,order,3));
        CHECK(draw(gpu,cubeEye)==partial);
        const uint32_t reset[]={0,n};
        CHECK(UINative3D_SetOpaqueOrder(gpu,reset,1));
        CHECK(commit());
    }
    {
        const float bad[]{0,2,0,0}, plane[]{0,-1,0,120};
        float options[8]={1,0,0,0,1,0,0,0};
        std::vector<float> sky(512*256*4,2.f);
        CHECK(!UINative3D_SetAtmosphere(gpu,options,sky.data(),1));
        sky[0]=std::numeric_limits<float>::quiet_NaN();
        CHECK(!UINative3D_SetAtmosphere(gpu,options,sky.data(),512*256));
        sky[0]=2.f;
        CHECK(UINative3D_SetAtmosphere(gpu,options,sky.data(),512*256));
        CHECK(UINative3D_SetAtmosphere(gpu,options,nullptr,0));
        CHECK(!UINative3D_SetReflectionPlane(gpu,bad));
        CHECK(UINative3D_SetReflectionPlane(gpu,plane));
        CHECK(commit());
        CHECK(draw(gpu,cubeEye)==original);
        for(float surface : {-901.f,-902.f}) {
            for(unsigned v=0;v<6;++v) material[v*12+1]=surface;
            CHECK(UINative3D_SetReflectionPlane(gpu,plane));
            CHECK(commit());
            auto withView=draw(gpu,cubeEye);
            CHECK(UINative3D_SetReflectionPlane(gpu,nullptr));
            CHECK(commit());
            auto fallback=draw(gpu,cubeEye);
            unsigned changed=0;
            for(size_t i=0;i<fallback.size();i+=4) changed+=std::memcmp(&fallback[i],&withView[i],3)!=0;
            CHECK(changed>500);
            CHECK(changed<countChanged(original));
        }
        for(unsigned v=0;v<6;++v) material[v*12+1]=0;
        CHECK(UINative3D_SetReflectionPlane(gpu,nullptr));
        CHECK(commit());
        CHECK(draw(gpu,cubeEye)==original);
    }
    {
        auto patch=input;
        std::vector<uint8_t> pixels(input.rgba,input.rgba+input.texBytes);
        for(size_t i=0;i<pixels.size();i+=4) pixels[i]=255-pixels[i];
        patch.rgba=pixels.data();
        const uint32_t badBox[]={input.texWidth,0,1,1};
        CHECK(!UINative3D_UpdateTexture(gpu,&patch,badBox,1));
        const uint32_t side=input.texWidth/2;
        const uint32_t boxes[]={0,0,side,input.texHeight, side,0,input.texWidth-side,input.texHeight};
        CHECK(UINative3D_UpdateTexture(gpu,&patch,boxes,2));
        CHECK(original!=draw(gpu,cubeEye));
        CHECK(UINative3D_UpdateTexture(gpu,&input,boxes,2));
        CHECK(original==draw(gpu,cubeEye));
    }
    const uint32_t spans[]={0,3, 6,6}, invalid[]={0,3, 0,6};
    CHECK(!UINative3D_UpdateRanges(gpu,&input,invalid,2));
    mesh.vertices[0].x+=70;
    for (uint32_t i=6;i<12;++i) mesh.vertices[i].x+=12;
    mesh.vertices[6].v=std::numeric_limits<float>::quiet_NaN();
    CHECK(!UINative3D_UpdateRanges(gpu,&input,spans,2));
    mesh.vertices[6].v=1;
    // Values outside the requested spans must never contaminate retained streams.
    const auto saved=mesh.vertices[4];
    mesh.vertices[4].u=std::numeric_limits<float>::infinity();
    CHECK(UINative3D_UpdateRanges(gpu,&input,spans,2));
    CHECK(!UINative3D_UpdateRanges(gpu,&input,nullptr,0));
    material[12*4+5]=2;
    material[12*8+3]=2;
    CHECK(!commit());
    material[12*8+3]=0;
    material[0]=.5f;
    CHECK(commit());
    mesh.vertices[4]=saved;
    material[12*4+5]=0;
    auto patched=draw(gpu,cubeEye);
    CHECK(patched!=original);
    CHECK(UINative3D_UpdateGeometry(gpu,&input));
    CHECK(commit());
    CHECK(patched==draw(gpu,cubeEye));
    // Shrink without uploading any bytes. Grow through an allocation
    // boundary while a preceding update is still waiting for the draw.
    input.indexCount=input.vertexCount=6;
    CHECK(UINative3D_UpdateRanges(gpu,&input,nullptr,0));
    CHECK(commit());
    const uint32_t first[]={0,3};
    mesh.vertices[1].z-=120;
    CHECK(UINative3D_UpdateRanges(gpu,&input,first,1));
    CHECK(commit());
    const uint32_t size=3072;
    for (auto i=uint32_t(mesh.vertices.size());i<size;++i) {
        mesh.indices.push_back(i);
        mesh.vertices.push_back({});
    }
    input=mesh.texturedView();
    material.resize(size*12);
    const uint32_t tail[]={6,size-6}, gap[]={9,size-9};
    CHECK(!UINative3D_UpdateRanges(gpu,&input,gap,1));
    CHECK(UINative3D_UpdateRanges(gpu,&input,tail,1));
    CHECK(commit());
    auto grown=draw(gpu,cubeEye);
    CHECK(grown!=patched);
    CHECK(UINative3D_Upload(gpu,&input));
    CHECK(commit());
    CHECK(grown==draw(gpu,cubeEye));

    // Use a constant projection so every receiver samples the same
    // texel. Changing one float4 must light the same pixels as a full map.
    fx[3]=fx[20]=fx[21]=fx[22]=fx[23]=fx[25]=1;
    fx[116]=-256;
    std::vector<float> depth(16+256*256,0);
    depth[3]=depth[7]=depth[11]=.5f;
    depth[14]=1;
    auto shadow=[&] {
        CHECK(UINative3D_SetMappedEffects(gpu,fx,material.data(),size,size,depth.data(),
            uint32_t(depth.size()/4)));
        return draw(gpu,cubeEye);
    };
    auto dark=shadow();
    const uint32_t pixel=16+128*256+128;
    const uint32_t one[]={pixel/4,1}, header[]={3,1};
    CHECK(!UINative3D_SetShadowRanges(gpu,header,1));
    CHECK(UINative3D_SetShadowRanges(gpu,one,1));
    depth[pixel]=1;
    auto light=shadow();
    CHECK(light!=dark);
    CHECK(light==shadow());
    depth[pixel]=0;
    CHECK(shadow()==dark);
    CHECK(UINative3D_SetShadowRanges(gpu,nullptr,0));
    depth[14]=0; // filter parameters are outside the retained plane
    CHECK(shadow()==light);
    depth[pixel]=1;
    depth[14]=1;
    CHECK(shadow()==light);
    depth[pixel]=0;
    depth[11]=.75f;
    CHECK(UINative3D_SetShadowRanges(gpu,nullptr,0)); // basis invalidates hint
    CHECK(shadow()==dark);
    depth[pixel]=1;
    CHECK(shadow()==light); // hint consumed exactly once

    // A directional GPU shadow pass packs D32 into the same buffer as
    // the CPU map, with compact reflection records immediately afterwards.
    depth[0]=depth[5]=depth[10]=.001f;
    depth[15]=1;
    std::vector<float> compact(depth.begin(),depth.begin()+16);
    compact.resize(24);
    compact[19]=1;
    const float caster[]={-1500,-1000,-700, 1500,-1000,-700, 0,2000,-700};
    auto deviceShadow=[&](bool extra) {
        CHECK(UINative3D_SetGpuShadow(gpu,extra?caster:nullptr,extra?1:0));
        CHECK(UINative3D_SetMappedEffects(gpu,fx,material.data(),size,size,compact.data(),6));
        return draw(gpu,cubeEye);
    };
    CHECK(!UINative3D_SetGpuShadow(gpu,nullptr,1));
    // A cached off-camera stream must invalidate on a single changed triangle.
    const auto withoutExtra=deviceShadow(false);
    CHECK(withoutExtra!=dark);
    std::vector<float> fixedCasters(16384*9,0);
    std::copy(caster,caster+9,fixedCasters.end()-9);
    auto cachedShadow=[&]() {
        CHECK(UINative3D_SetGpuShadow(gpu,fixedCasters.data(),16384));
        CHECK(UINative3D_SetMappedEffects(gpu,fx,material.data(),size,size,compact.data(),6));
        return draw(gpu,cubeEye);
    };
    CHECK(cachedShadow()==dark);
    CHECK(cachedShadow()==dark);
    fixedCasters[0]=std::numeric_limits<float>::infinity();
    CHECK(!UINative3D_SetGpuShadow(gpu,fixedCasters.data(),16384));
    std::fill(fixedCasters.begin(),fixedCasters.end(),0.f);
    CHECK(cachedShadow()==withoutExtra);
    CHECK(deviceShadow(true)==dark);
    compact[10]=0;
    CHECK(deviceShadow(false)==light);
    fx[116]=-2048;
    compact[10]=.001f;
    CHECK(deviceShadow(true)==dark);
    compact[10]=0;
    CHECK(deviceShadow(false)==light);
    fx[116]=-256;
    depth[15]=0;
    std::fill(depth.begin()+16,depth.end(),0.f);
    CHECK(shadow()==dark); // switch back to the CPU map

    // The hidden triangle sits behind the receiver in the camera, but
    // between it and the sun. Nearest atlas alpha decides whether it casts.
    Mesh mask;
    for (float z:{-100.f,-500.f}) {
        for (std::array<float,2> p : {std::array<float,2>{-60,-60},{60,-60},{0,60}}) {
            const float scale=z==-100.f?1.f:4.f;
            mask.indices.push_back(uint32_t(mask.vertices.size()));
            mask.vertices.push_back({p[0]*scale,p[1]*scale,z,1,1,1,z==-100.f?.75f:.25f,.5f});
        }
    }
    input=mask.view();
    const uint8_t tex[]={255,255,255,0,255,255,255,255};
    input.rgba=tex; input.texWidth=2; input.texHeight=1; input.texBytes=8;
    std::fill_n(material.data(),6*12,0.f);
    for (unsigned v=0;v<6;++v) {
        material[v*12]=1;
        material[v*12+1]=v<3?0.f:.5f;
    }
    fx[25]=0; fx[26]=-1;
    fx[114]=2;
    fx[116]=-2048;
    compact[10]=.001f;
    compact[12]=.001f;
    compact[15]=0;
    CHECK(UINative3D_Upload(gpu,&input));
    auto maskedMap=[&] {
        CHECK(UINative3D_SetGpuShadow(gpu,nullptr,0));
        CHECK(UINative3D_SetMappedEffects(gpu,fx,material.data(),6,6,compact.data(),4));
        return draw(gpu,{0,0,0,0,0,60,1,1000});
    };
    auto transparent=maskedMap();
    for (unsigned v=3;v<6;++v) mask.vertices[v].u=.75f;
    const uint32_t changed[]={3,3};
    CHECK(UINative3D_UpdateRanges(gpu,&input,changed,1));
    auto blocked=maskedMap();
    CHECK(transparent[(150*480+240)*4]>blocked[(150*480+240)*4]+100);
    for (unsigned v=3;v<6;++v) material[v*12]=.25f;
    CHECK(UINative3D_UpdateRanges(gpu,&input,changed,1));
    CHECK(transparent==maskedMap());

    // Two coplanar triangles must resolve the depth tie in submission order.
    // A third translucent layer stays physically last in both renders.
    Mesh order;
    for (unsigned layer=0;layer<3;++layer) {
        const float z=layer==2?-80.f:-100.f;
        for (std::array<float,2> p : {std::array<float,2>{-50,-50},{50,-50},{0,50}}) {
            order.indices.push_back(uint32_t(order.vertices.size()));
            order.vertices.push_back({p[0],p[1],z,float(layer==0),float(layer==1),float(layer==2),0,0});
        }
    }
    input=order.view();
    std::fill_n(fx,120,0.f);
    fx[119]=4; // base color
    std::fill_n(material.data(),9*12,0.f);
    for (unsigned i=0;i<9;++i) material[i*12]=i<6?1.f:.4f;
    auto effects=[&] {CHECK(UINative3D_SetMappedEffects(gpu,fx,material.data(),9,6,tree,1));};
    auto render=[&] {return draw(gpu,{0,0,0,0,0,60,1,1000});};
    const uint32_t reversed[]={3,3,0,3}, twice[]={0,3,0,3}, extra[]={0,9}, bad[]={1,3};
    CHECK(UINative3D_Upload(gpu,&input));
    CHECK(!UINative3D_SetOpaqueOrder(gpu,reversed,2));
    effects();
    auto normal=render();
    CHECK(UINative3D_SetOpaqueOrder(gpu,reversed,2));
    CHECK(!UINative3D_SetOpaqueOrder(gpu,reversed,1));
    CHECK(!UINative3D_SetOpaqueOrder(gpu,twice,2));
    CHECK(!UINative3D_SetOpaqueOrder(gpu,extra,1));
    CHECK(!UINative3D_SetOpaqueOrder(gpu,bad,1));
    auto reordered=render();
    CHECK(normal!=reordered);
    CHECK(UINative3D_UpdateRanges(gpu,&input,nullptr,0));
    effects();
    CHECK(normal==render());
    std::swap_ranges(order.vertices.begin(),order.vertices.begin()+3,order.vertices.begin()+3);
    CHECK(UINative3D_UpdateGeometry(gpu,&input));
    effects();
    CHECK(reordered==render());

}

Bytes exercise(UINative3DBackend backend, const char* image) {
    auto scene = makeContext(backend);
    auto* gpu = scene.get();
    std::printf("%s: %s\n", backendName(backend), UINative3D_Adapter(gpu));

    // Exact receiver/caster geometry + FPS eye of verifyFlatReceiver in
    // test_virtual_shadows.c. This checks projection and coverage, NOT VSM.
    UINative3DCamera eye{0, 0, 0, 0, -15, 78, 1, 2000};
    const float floor[] = {-260,120,-120, 260,120,-120, 260,120,-520, -260,120,-520};
    const float top[] = {-45,10,-275, 45,10,-275, 45,10,-365, -45,10,-365};
    Mesh fixture;
    fixture.quad(floor, .2f, .4f, .9f);
    fixture.quad(top, .9f, .2f, .1f);
    auto input = fixture.view();
    uint8_t small[12]{};
    CHECK(!UINative3D_Render(gpu, &eye, 1, 1, sky, small, sizeof small));
    CHECK(UINative3D_Upload(gpu, &input));
    CHECK(!UINative3D_Render(gpu, &eye, 2, 2, sky, small, sizeof small));
    CHECK(!UINative3D_Render(gpu, &eye, 8193, 1, sky, small, sizeof small));
    auto first = draw(gpu, eye);
    CHECK(first == draw(gpu, eye));
    unsigned blue = 0, red = 0;
    for (size_t i = 0; i < first.size(); i += 4) {
        if (first[i+2] > 200 && first[i] < 90) ++blue;
        if (first[i] > 200 && first[i+2] < 90) ++red;
    }
    std::printf("Scene3D fixture: %u receiver, %u caster pixels\n", blue, red);
    CHECK(blue > 18000 && red > 35);
    CHECK(first[(180 * 480 + 240) * 4 + 2] > 200);
    CHECK(first[(100 * 480 + 240) * 4 + 2] == sky[2]);
    CHECK(countChanged(draw(gpu, eye, 317, 199)) > 8000); // non-aligned row pitch
    CHECK(draw(gpu, eye) == first); // resize back, same upload
    // The top spans y = 150 + 10 + 0.35 * [-365, -275] in Mode25D.
    auto flat = eye;
    flat.pitch = 0;
    CHECK(!UINative3D_Set25DScale(gpu, -1));
    CHECK(!UINative3D_Set25DScale(gpu, std::numeric_limits<float>::quiet_NaN()));
    CHECK(UINative3D_Set25DScale(gpu, 1));
    auto projected = draw(gpu, flat);
    CHECK(projected[(45 * 480 + 240) * 4] > 200);
    CHECK(projected[(45 * 480 + 290) * 4] == sky[0]);
    flat.z = -100;
    auto shifted = draw(gpu, flat);
    CHECK(shifted[(45 * 480 + 240) * 4] == sky[0]);
    CHECK(shifted[(80 * 480 + 240) * 4] > 200);
    CHECK(UINative3D_Set25DScale(gpu, 0));
    CHECK(draw(gpu, eye) == first);
    auto turned = eye;
    turned.yaw = 180;
    CHECK(!countChanged(draw(gpu, turned))); // no stale depth or color
    turned.pitch = std::numeric_limits<float>::quiet_NaN();
    CHECK(!UINative3D_Render(gpu, &turned, 1, 1, sky, small, sizeof small));
    auto invalid = input;
    invalid.indexCount -= 1;
    CHECK(!UINative3D_Upload(gpu, &invalid));
    fixture.indices[0] = input.vertexCount;
    CHECK(!UINative3D_Upload(gpu, &input));
    fixture.indices[0] = 0;
    fixture.vertices[0].x = std::numeric_limits<float>::infinity();
    CHECK(!UINative3D_Upload(gpu, &input));
    CHECK(draw(gpu, eye) == first); // earlier upload is independent of CPU data

    // Near quad goes first; the distant quad must never paint over it.
    Mesh overlap;
    overlap.quad({-20,20,-100, 20,20,-100, 20,-20,-100, -20,-20,-100}, 1, 0, 0);
    overlap.quad({-100,100,-200, 100,100,-200, 100,-100,-200, -100,-100,-200}, 0, 1, 0);
    eye.pitch = 0;
    input = overlap.view();
    CHECK(UINative3D_Upload(gpu, &input));
    auto depth = draw(gpu, eye);
    CHECK(depth[(150 * 480 + 240) * 4] > 250);
    CHECK(depth[(150 * 480 + 300) * 4 + 1] > 250);
    std::rotate(overlap.indices.begin(), overlap.indices.begin() + 6, overlap.indices.end());
    CHECK(UINative3D_Upload(gpu, &input));
    CHECK(draw(gpu, eye) == depth);
    auto clipped = eye;
    clipped.nearZ = 120;
    CHECK(draw(gpu, clipped)[(150 * 480 + 240) * 4 + 1] > 250);
    clipped.farZ = 180;
    CHECK(!countChanged(draw(gpu, clipped)));

    // Asymmetric texture detects V inversion and bad pitch/row copies.
    Mesh card;
    card.quad({-80,80,-150, 80,80,-150, 80,-80,-150, -80,-80,-150}, 1, 1, 1);
    uint8_t tex[] = {255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255};
    input = card.view();
    input.texWidth = input.texHeight = 2;
    input.rgba = tex;
    input.texBytes = sizeof tex - 1;
    CHECK(!UINative3D_Upload(gpu, &input));
    input.texBytes = sizeof tex;
    CHECK(UINative3D_Upload(gpu, &input));
    auto sampled = draw(gpu, eye);
    CHECK(sampled[(80 * 480 + 170) * 4] > 245);
    CHECK(sampled[(80 * 480 + 310) * 4 + 1] > 245);
    CHECK(sampled[(220 * 480 + 170) * 4 + 2] > 245);
    CHECK(sampled[(220 * 480 + 310) * 4 + 1] > 245);

    // Three visible faces, a floor, and back-facing surfaces competing for
    // depth. Data is uploaded once, then both cameras render the same batch.
    auto cube = cubeFixture();
    input = cube.view();
    CHECK(UINative3D_Upload(gpu, &input));
    auto front = draw(gpu, eye);
    eye = cubeEye;
    auto final = draw(gpu, eye);
    CHECK(front != final && countChanged(final) > 30000);
    CHECK(final == draw(gpu, eye));
    if (backend == UI_NATIVE_3D_D3D12) {
        // A portrait in a campaign frame must not disable lighting for the
        // whole scene. Only the cutoff lane accepts the portrait surface IDs.
        float fx[120]{}, tree[4]{};
        std::vector<float> material(input.vertexCount * 12, 0.f);
        auto upload = [&] {
            return UINative3D_SetMappedEffects(gpu, fx, material.data(),
                input.vertexCount, input.indexCount, tree, 1);
        };
        material[1] = -334.f;
        material[13] = -335.f;
        CHECK(!upload());
        fx[119] = -4.f;
        CHECK(upload());
        material[13] = -336.f;
        CHECK(upload());
        material[13] = -337.f; // June garment tag
        CHECK(upload());
        for (float tag:{734.f,738.f,740.f,741.f,742.f,743.f,744.f,745.f,746.f,747.f,748.f,749.f,
                       1560.f,1562.f,1564.f,1566.f,1568.f,1574.f,1575.f}) {
            material[13]=-tag;
            CHECK(upload());
        }
        for (float tag:{739.f,740.5f,750.f,1563.f,1576.f}) {
            material[13]=-tag;
            CHECK(!upload());
        }
        material[13] = -904.f; // Backlit display
        CHECK(upload());
        material[13] = -904.5f;
        CHECK(!upload());
        material[13] = -338.f;
        CHECK(!upload());
        material[13] = 0.f;
        material[14] = -335.f;
        CHECK(!upload());
        material[14] = 0.f;
        // Reflections follow the depth atlas. Exercise a legacy flat leaf,
        // forward-only traversal and a facade referencing one pane.
        fx[3] = 1.f;
        fx[25] = 1.f;
        fx[116] = -256.f;
        constexpr size_t base = 16 + 256 * 256;
        std::vector<float> packed(base + 8, 0.f);
        auto mapped = [&] {
            return UINative3D_SetMappedEffects(gpu, fx, material.data(), input.vertexCount,
                input.indexCount, packed.data(), uint32_t(packed.size() / 4));
        };
        packed[15] = 1.f;
        packed[base + 3] = 1.f;
        CHECK(mapped());
        packed[15] = -3.f;
        CHECK(!mapped()); // truncated tree
        packed.resize(base + 24 + 20);
        packed[base + 3] = 0.f;
        packed[base + 11] = packed[base + 19] = 1.f;
        CHECK(!mapped()); // skip to self
        packed[base + 7] = 3.f;
        packed[base + 15] = 4.f;
        packed[base + 29] = 1.f;
        CHECK(mapped());
        packed[base + 29] = 6.f;
        CHECK(!mapped()); // pane beyond end of buffer
        packed[base + 29] = 1.f;
        packed[base + 15] = 6.f;
        CHECK(!mapped()); // incomplete face table
        exerciseRanges(gpu);
    }
    if (image) save(image, final, 480, 300);
    final.insert(final.end(), sampled.begin(), sampled.end());
    final.insert(final.end(), first.begin(), first.end());
    return final;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) return 2;
    try {
        const char* image = argc == 3 ? argv[2] : nullptr;
        if (!std::strcmp(argv[1], "bench-d3d12")) benchmark(UI_NATIVE_3D_D3D12, image);
        else if (!std::strcmp(argv[1], "bench-vulkan")) benchmark(UI_NATIVE_3D_VULKAN, image);
        else if (!std::strcmp(argv[1], "bench-metal")) benchmark(UI_NATIVE_3D_METAL, image);
        else if (!std::strcmp(argv[1], "aa-d3d12")) exerciseAA(UI_NATIVE_3D_D3D12, image);
        else if (!std::strcmp(argv[1], "aa-vulkan")) exerciseAA(UI_NATIVE_3D_VULKAN, image);
        else if (!std::strcmp(argv[1], "aa-metal")) exerciseAA(UI_NATIVE_3D_METAL, image);
        else if (!std::strcmp(argv[1], "compare-aa") && !image) {
            auto a = exerciseAA(UI_NATIVE_3D_D3D12, nullptr);
            auto b = exerciseAA(UI_NATIVE_3D_VULKAN, nullptr);
            for (unsigned samples : {2u, 4u}) {
                if (a[samples].empty() || b[samples].empty()) continue;
                CHECK(a[samples].size() == b[samples].size());
                size_t differences = 0;
                for (size_t i = 0; i < a[samples].size(); i += 4) {
                    int delta = 0;
                    for (int c = 0; c < 4; ++c)
                        delta = std::max(delta, std::abs(int(a[samples][i+c]) - int(b[samples][i+c])));
                    differences += delta > 2;
                }
                std::printf("MSAA %ux cross-API: %zu of %zu pixels outside 2/255\n",
                            samples, differences, a[samples].size()/4);
                CHECK(differences < a[samples].size()/400); // <1%; sample positions may differ.
            }
        }
        else if (!std::strcmp(argv[1], "compare")) {
            auto a = exercise(UI_NATIVE_3D_D3D12, nullptr);
            auto b = exercise(UI_NATIVE_3D_VULKAN, nullptr);
            CHECK(a.size() == b.size());
            unsigned mismatches = 0;
            for (size_t i = 0; i < a.size(); i += 4) {
                for (int c = 0; c < 4; ++c) {
                    if (std::abs(int(a[i+c]) - int(b[i+c])) > 2) {
                        ++mismatches;
                        break;
                    }
                }
            }
            std::printf("Cross-API: %u of %zu pixels outside 2/255 tolerance\n", mismatches, a.size()/4);
            CHECK(size_t(mismatches) * 1000 < a.size()/4);
        } else if (!std::strcmp(argv[1], "d3d12")) exercise(UI_NATIVE_3D_D3D12, image);
        else if (!std::strcmp(argv[1], "vulkan")) exercise(UI_NATIVE_3D_VULKAN, image);
        else if (!std::strcmp(argv[1], "metal")) exercise(UI_NATIVE_3D_METAL, image);
        else return 2;
        return 0;
    } catch (const NoMetalDevice&) {
        std::fprintf(stderr, "Metal: no system default device\n");
        return 77;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
