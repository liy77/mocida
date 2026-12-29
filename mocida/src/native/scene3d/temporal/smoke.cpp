#include "native_scene3d_fixture.hpp"
#include <cstdio>
#include <memory>
#include <algorithm>

using namespace mocida3d_test;
#define VERIFY(x) do { if(!(x)){std::fprintf(stderr,"Failed %d %s\n",__LINE__,UINative3D_Error());return 1;} } while(false)

int main(int argc,char**) {
    std::unique_ptr<UINative3D,decltype(&UINative3D_Destroy)> scene(
        UINative3D_Create(UI_NATIVE_3D_D3D12),UINative3D_Destroy);
    auto* gpu=scene.get();
    VERIFY(gpu);
    auto source=cubeFixture();
    Mesh mesh;
    for(auto i:source.indices) {
        mesh.indices.push_back(uint32_t(mesh.vertices.size()));
        mesh.vertices.push_back(source.vertices[i]);
    }
    auto input=mesh.texturedView();
    std::vector<float> material(input.vertexCount*12);
    for(size_t i=0;i<material.size();i+=12) material[i]=1;
    float fx[120]={1,1,1}, tree[4]{}, params[12]{};
    fx[115]=1;
    const char* fragment=R"(float4 finish(float4 p:SV_Position):SV_Target {
        return float4(.2+.6*frac(p.x/300.),.2+.6*frac(p.y/220.),.6,1);
    })";
    VERIFY(UINative3D_SetSampleCount(gpu,4));
    VERIFY(UINative3D_Upload(gpu,&input));
    VERIFY(UINative3D_SetMappedEffects(gpu,fx,material.data(),input.vertexCount,input.indexCount,tree,1));
    VERIFY(UINative3D_SetPostChain(gpu,1,params,&fragment));
    for(unsigned w:{1280,961}) {
        unsigned h=w*9/16;
        std::vector<uint8_t> out(w*h*4+16,0xcc);
        std::vector<uint32_t> mid(w*h);
        int count=0;
        auto eye=cubeEye;
        for(int i=0;i<18;i++) {
            eye.yaw+=.15f;
            UINative3D_BeginTemporalFrame(i==0 || i==12);
            VERIFY(UINative3D_Render(gpu,&eye,w,h,sky,out.data(),w*h*4));
            VERIFY(out[w*h*4]==0xcc);
            VERIFY(out[0]!=out[4*128]);
            VERIFY(!UINative3D_TakeIntermediate(mid.data(),mid.size()-1));
            if(UINative3D_TakeIntermediate(mid.data(),mid.size())) {
                VERIFY(i!=0 && i!=12);
                VERIFY(!UINative3D_TakeIntermediate(mid.data(),mid.size()));
                auto mm=std::minmax_element(mid.begin(),mid.end());
                VERIFY(*mm.first!=*mm.second);
                ++count;
            }
        }
        std::printf("width %u midpoint %d\n",w,count);
        VERIFY(argc>1 ? count>0 : count==0);
    }
}
