// Preorder BVH. Internal .w is the first node beyond this subtree.
// Return material, distance and local position for world-space shading.
vec4 traceWorld(vec3 origin, vec3 ray, inout float distanceLimit) {
    vec3 safeDir = mix(vec3(-1.), vec3(1.), greaterThanEqual(ray,vec3(0.)))
                 * max(abs(ray), vec3(1e-7));
    vec3 invDir = 1.0 / safeDir;
    vec4 hit = vec4(0.);
    int end = clamp(int(rayInfo.x), 0, 479);
    for (int i=0; i<end;) {
        vec4 lo = rayNodes[2*i];
        vec4 hi = rayNodes[2*i+1];
        vec3 a = (lo.xyz-origin)*invDir, b = (hi.xyz-origin)*invDir;
        vec3 front = min(a,b), back = max(a,b);
        float t = max(max(front.x,front.y),front.z);
        float exitT = min(min(back.x,back.y),back.z);
        bool inside = exitT >= max(.001,t) && t < distanceLimit;
        if (lo.w == 0.) {
            i = inside ? i+1 : max(i+1,int(hi.w));
            continue;
        }
        ++i;
        if (!inside) continue;
        vec3 center = (lo.xyz+hi.xyz)*.5;
        vec3 radius = max((hi.xyz-lo.xyz)*.5,vec3(.0001));
        if (hi.w > .5) {
            vec3 p = (origin-center)/radius, d = ray/radius;
            float aa = dot(d,d), bb = dot(p,d);
            float disc = bb*bb-aa*(dot(p,p)-1.);
            if (disc < 0.) continue;
            t = (-bb-sqrt(disc))/max(aa,1e-14);
        }
        if (t <= .001 || t >= distanceLimit) continue;
        distanceLimit = t;
        hit = vec4((origin+ray*t-center)/radius,lo.w);
    }
    return hit;
}
