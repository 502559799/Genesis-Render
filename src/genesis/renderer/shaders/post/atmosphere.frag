// HDR resolve, before temporal accumulation. Depth is sampled in target row order.
#include "common/genesis_shader.h"
GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_hdr_color);
GS_TEX2D(0, 2, u_scene_depth);

GS_UBO(0, 0, Atmosphere)
{
    mat4 inv_vp;
    vec4 eye_clip;       // camera position, zero-to-one depth
    vec4 grid;           // first probe, spacing
    vec4 params;         // bounce strength, height fog extinction, cloud cover, steps
    vec4 layer;          // cloud base, wind displacement, orthographic, fog height
    vec4 sun;            // direction to sun, intensity
    vec4 light_color;
    // 6x3x6 probes. Six irradiance lobes with first distance moment in alpha.
    // Last two records hold second moments (+X,+Y,+Z and -X,-Y,-Z) and validity.
    vec4 probes[864];
};

vec3 worldAt(float d)
{
    vec4 h = inv_vp * vec4(v_uv * 2.0 - 1.0, eye_clip.w > 0.5 ? d : d*2.0-1.0, 1.0);
    return h.xyz / max(h.w, 0.000001);
}

vec3 bounce(vec3 world, vec3 n)
{
    vec3 p = (world-grid.xyz)/grid.w + 0.055*n;
    vec3 limit = vec3(5,2,5);
    vec3 edge = min(p,limit-p);
    float fade = smoothstep(-0.45,0.1,min(edge.x,min(edge.y,edge.z)));
    if (fade <= 0.0) return vec3(0);
    vec3 cell = clamp(floor(p),vec3(0),limit-1.0);
    vec3 f = clamp(p-cell,vec3(0),vec3(1));
    vec3 total = vec3(0);
    float weights = 0.0;
    ivec3 face = ivec3(0,1,2) + ivec3(step(vec3(0),-n))*3;
#ifdef GS_COMPACT_ATMOSPHERE
    // Tetrahedral interpolation on low-end devices visits four corners of
    // the same cell. Keep visibility moments and the facing term per probe.
    int first = f.x>=f.y && f.x>=f.z ? 1 : (f.y>=f.z ? 2 : 4);
    int last = f.z<=f.x && f.z<=f.y ? 4 : (f.y<=f.x ? 2 : 1);
    float hi = max(max(f.x,f.y),f.z), lo = min(min(f.x,f.y),f.z);
    float mid = clamp(f.x+f.y+f.z-hi-lo,lo,hi);
    vec4 bary = vec4(1.0-hi,hi-mid,mid-lo,lo);
    ivec4 corners = ivec4(0, first, 7-last, 7);
    for (int j=0;j<4;++j)
    {
        int i = corners[j];
#else
    for (int i=0;i<8;++i)
    {
#endif
        vec3 side = vec3(i&1,(i>>1)&1,(i>>2)&1);
        vec3 q = cell+side;
        int b = 8*int(q.x+q.y*6.0+q.z*18.0);
        vec4 second = probes[b+6];
        if (second.w < 0.5) continue;
        vec3 delta = p-q;
        float dist = max(length(delta),0.0001);
        vec3 dir = delta/dist;
        float facing = clamp(0.5-0.5*dot(n,dir),0.0,1.0);
#ifdef GS_COMPACT_ATMOSPHERE
        float weight = bary[j]*(0.04+facing*facing);
#else
        vec3 w = mix(1.0-f,f,side);
        float weight = w.x*w.y*w.z*(0.04+facing*facing);
#endif
        vec3 a = abs(dir);
        int axis = a.x>a.y ? (a.x>a.z?0:2) : (a.y>a.z?1:2);
        bool neg = dir[axis]<0.0;
        float mean = probes[b+axis+(neg?3:0)].w;
        float m2 = neg?probes[b+7][axis]:second[axis];
        float variance = max(0.0025,m2-mean*mean);
        float gap = max(dist-mean-0.06,0.0);
        float visibility = variance/(variance+gap*gap);
        weight *= visibility*visibility*visibility;
        vec3 irr = probes[b+face.x].rgb*n.x*n.x + probes[b+face.y].rgb*n.y*n.y
                 + probes[b+face.z].rgb*n.z*n.z;
        total += irr*weight;
        weights += weight;
    }
    return total * (fade/max(weights,0.025));
}

float hash3(vec3 p)
{
    p = fract(p*vec3(0.1031,0.1030,0.0973));
    p += dot(p,p.yzx+33.33);
    return fract((p.x+p.y)*p.z);
}
float volumeNoise(vec3 p)
{
    vec3 i=floor(p), f=fract(p);
    f=f*f*(3.0-2.0*f);
    vec4 low=vec4(hash3(i),hash3(i+vec3(1,0,0)),hash3(i+vec3(0,1,0)),hash3(i+vec3(1,1,0)));
    vec4 high=vec4(hash3(i+vec3(0,0,1)),hash3(i+vec3(1,0,1)),hash3(i+vec3(0,1,1)),hash3(i+1.0));
    vec4 v=mix(low,high,f.z);
    return mix(mix(v.x,v.y,f.x),mix(v.z,v.w,f.x),f.y);
}

float cloud(vec3 pos, float footprint)
{
    float h = (pos.y-layer.x)/7.0;
    if (h<=0.0 || h>=1.0) return 0.0;
    vec3 p = pos*vec3(0.16,0.24,0.16)+vec3(layer.y,0,layer.y*0.37);
    // Filter octaves below the integration step. Grazing rays can travel
    // many world units between samples, even with a high step count.
    vec3 detail = 1.0-smoothstep(vec3(0.35),vec3(1.1),footprint*vec3(0.34,0.72,1.46));
    float field = 0.5 + 0.55*(volumeNoise(p)-0.5);
    if (detail.x>0.0) field += 0.26*detail.x*(volumeNoise(p*2.13)-0.5);
    if (detail.y>0.0) field += 0.13*detail.y*(volumeNoise(p*4.5)-0.5);
    if (detail.z>0.0) field += 0.06*detail.z*(volumeNoise(p*9.1)-0.5);
    float profile = smoothstep(0.0,0.19,h)*(1.0-smoothstep(0.48,1.0,h));
    return smoothstep(0.745-params.z*0.55,0.88-params.z*0.55,field)*profile;
}

void main()
{
    float depth = textureLod(u_scene_depth,v_uv,0.0).r;
    vec3 world = worldAt(depth);
    vec3 origin = layer.z>0.5 ? worldAt(0.0) : eye_clip.xyz;
    vec3 ray = world-origin;
    float distanceToScene = length(ray);
    ray /= max(distanceToScene,0.0001);
    vec3 norm = cross(dFdx(world),dFdy(world));
    norm *= inversesqrt(max(dot(norm,norm),1e-18));
    if(dot(norm,ray)>0.0) norm=-norm;
    vec3 color = textureLod(u_hdr_color,v_uv,0.0).rgb;
    if (depth<0.999999 && params.x>0.0 && dot(norm,norm)>0.5)
    {
        // No G-buffer in the forward path: estimate receiver tint from linear scene color.
        vec3 tint = clamp(0.35+sqrt(max(color,vec3(0))),vec3(0.35),vec3(1));
        color += params.x*tint*bounce(world,norm);
    }

    vec3 scatter = vec3(0);
    float trans = 1.0;
    float mu=dot(ray,sun.xyz);
    float phase = 0.64/pow(max(1.36-1.2*mu,0.16),1.5);
    vec3 sunlight=light_color.rgb*sun.w;
    vec3 air=vec3(0.26,0.38,0.57)+sunlight*(0.042+0.022*phase);
    // Background depth is the sky, even when the camera far plane is close.
    float endT = depth>=0.999999 ? 150.0 : min(distanceToScene,150.0);
    float vertical = abs(ray.y)>0.0001 ? ray.y : (ray.y<0.0?-0.0001:0.0001);
    float t0=(layer.x-origin.y)/vertical, t1=(layer.x+7.0-origin.y)/vertical;
    float start = clamp(min(t0,t1),0.0,endT);
    float stop = clamp(max(t0,t1),0.0,endT);
    bool hasLayer = params.z>0.0 && stop>start;
#ifdef GS_COMPACT_ATMOSPHERE
    // Integrate the clamped exponential height field without
    // wind noise. Retain the full march on rays that intersect cloud cover.
    if (params.y > 0.0 && !hasLayer)
    {
        float h0 = origin.y-layer.w+4.0;
        float h1 = h0+ray.y*endT;
        float lo = min(h0,h1), hi = max(h0,h1);
        float dh = hi-lo;
        float mean = exp(-0.29*max(0.0,0.5*(h0+h1)));
        if (dh > 0.01)
        {
            float below = clamp(-lo,0.0,dh);
            float above = (exp(-0.29*max(lo,0.0))-exp(-0.29*max(hi,0.0)))/0.29;
            mean = (below+above)/dh;
        }
        trans = exp(-params.y*endT*exp(4.0*0.29)*mean);
        out_color = vec4(mix(air,color,trans),1.0);
        return;
    }
#endif
    if (params.y>0.0 || hasLayer)
    {
        // Divide the ray into disjoint intervals. Concentrate samples inside
        // the cloud slab, integrate low altitude haze in front and behind.
        if (!hasLayer) { start=endT; stop=endT; }
        for(int region=0;region<3;++region)
        {
            float lo = region==0?0.0:(region==1?start:stop);
            float hi = region==0?start:(region==1?stop:endT);
            if (hi<=lo || (region!=1 && params.y<=0.0)) continue;
            int count = region==1?int(params.w):max(4,int(params.w*0.5));
            float ds=(hi-lo)/float(count);
            // Break up coherent layers at grazing angles. The interleaved
            // phase is fixed in pixel space so a paused view stays stationary.
            float phaseNoise = fract(52.9829189*fract(dot(gl_FragCoord.xy,vec2(0.06711056,0.00583715))));
            float offset = mix(0.5,phaseNoise,region==1 ? smoothstep(0.3,1.3,ds) : 0.0);
            for(int i=0;i<count;++i)
            {
                if(trans<0.01) break;
                float t=lo+(float(i)+offset)*ds;
                vec3 pos=origin+ray*t;
                float footprint=max(ds,t*0.021);
                float c = region==1 ? cloud(pos,footprint) : 0.0;
                float mist = params.y*exp(-max(pos.y-layer.w,-4.0)*0.29);
                if (mist>0.00005 && ds<5.0)
                    mist *= 1.0+(1.0-smoothstep(1.5,5.0,ds))*(volumeNoise(pos*0.19+vec3(layer.y,0,0))-0.5);
                float extinction = mist+c*0.95;
                if(extinction<0.00001) continue;
                vec3 source = air*mist;
                if(c>0.0)
                {
                    float shadow = exp(-1.5*cloud(pos+sun.xyz*1.4,footprint)-2.7*cloud(pos+sun.xyz*4.2,footprint));
                    vec3 lit = vec3(0.10,0.16,0.26)+sunlight*shadow*(0.29+0.055*phase);
                    // Distant clouds lose contrast through intervening air.
                    lit = mix(lit,air,smoothstep(24.0,90.0,t));
                    source += lit*c*0.95;
                }
                float absorb=1.0-exp(-extinction*ds);
                scatter += trans*absorb*source/extinction;
                trans *= 1.0-absorb;
            }
        }
    }
    out_color=vec4(scatter+color*trans,1.0);
}
