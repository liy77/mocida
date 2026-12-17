/* Portable regression for the fixed-pose Chrome optical field (no SDL).
 * Expected swatches derived from Rune's MIT-licensed studio equations;
 * no reference screenshot or texture is loaded by the test. */
#include <uikit/material_metal.h>
#include <stdio.h>

int main(void) {
    const UIMetalState chrome=UIMetal_Make(32,58,260,160,40,0xe9ecf0,1.2f,0,UI_METAL_CHROME);
    UIMetalState moved=chrome;
    moved.time+=0.975f;
    UIMetalNoiseCache cache={0};
    const unsigned dark=UIMetal_Sample(&chrome,&cache,120.25f,40.25f);
    const unsigned bright=UIMetal_Sample(&chrome,&cache,110.25f,80.25f);
    const unsigned steel=UIMetal_Sample(&chrome,&cache,200.25f,38.25f);
    const unsigned shifted=UIMetal_Sample(&moved,&cache,120.25f,40.25f);
    if ((dark>>16)>39 || (bright>>16)<245 || (steel>>16)<124 || (steel>>16)>149 ||
        shifted==dark || UIMetal_Sample(&chrome,&cache,120.25f,40.25f)!=dark) {
        fprintf(stderr,"Chrome: %06x %06x %06x, moved=%06x\n",dark,bright,steel,shifted);
        return 1;
    }
    const UIMetalOptics gold=UIMetal_Preset(UI_METAL_GOLD), rose=UIMetal_Preset(UI_METAL_ROSE);
    const UIMetalOptics gun=UIMetal_Preset(UI_METAL_GUNMETAL);
    if (gold.tint!=0xf3c56bu || gold.light!=0xfff4dcu || gold.iridescence!=0.f ||
        rose.tint!=0xf2b7a2u || rose.light!=0xfff0eau || rose.iridescence!=.05f ||
        gun.tint!=0x8d949eu || gun.light!=0xe8f0ffu || gun.contrast!=1.35f || gun.iridescence!=.12f)
        return 1;
    const UIMetalState roseSameTint=UIMetal_Make(32,58,260,160,40,0xe9ecf0,1.2f,0,UI_METAL_ROSE);
    if (UIMetal_Sample(&roseSameTint,&cache,110.25f,80.25f)==bright) return 1;
    printf("Chrome keeps a dark horizon and white lights: %06x/%06x, moved=%06x\n",dark,bright,shifted);
    return 0;
}
