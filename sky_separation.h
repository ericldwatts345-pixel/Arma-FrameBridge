#pragma once

#define SWEEP_HLSL \
    "Texture2D<float> localChoice:register(t9),rawDepth:register(t10);\n" \
    "Texture2D<float4> oldPlate:register(t11);\n" \
    "RWTexture2D<unorm float4> nextPlate:register(u3),background:register(u4);\n" \
    "RWTexture2D<float> taggedZ:register(u5);\n" \
    "// Test linearity of projected inverse depth across the card. A curved\n" \
    "// helmet and a wire in front of a blade should keep their own geometry.\n" \
    "bool planar(int2 p,float d,int2 offset){\n" \
    "    float2 ends=float2(rawDepth[p-offset],rawDepth[p+offset]);\n" \
    "    return abs(ends.x+ends.y-2*d)<.000018+.055*abs(ends.x-ends.y) && all(abs(ends-d)<.008);\n" \
    "}\n" \
    "// RGB stores an observed background. Alpha identifies its provenance:\n" \
    "// 0 no observation, 1 clear, 2..9 recently uncovered, 10..15 occluded,\n" \
    "// 18..23 sky split, 24..29 terrain split, 30 same-frame sky, 31 crossing.\n" \
    "// Finite background previously visible behind the rotor. Reproject\n" \
    "// along the current ray and check convergence in the old depth map.\n" \
    "// Never copy an occluding passenger, the instrument panel or the sky\n" \
    "// across a horizon. Keep the old plate for at most six covered frames.\n" \
    "bool groundPlate(int2 p,float2 n,float4 sky,float2 rot,float3 h,\n" \
    "                 out float3 color,out float z,out float2 flow,out uint count){\n" \
    "    color=h;z=0;flow=rot;count=0;\n" \
    "    float2 delta=meta[0].xy-jitter;\n" \
    "    float2 q=p+.5+flow+delta;\n" \
    "    if(!inside(q))return false;\n" \
    "    float first=oldZ[int2(q)];\n" \
    "    if(first<=.997 || first>=.9999998)return false;\n" \
    "    float prior=first;\n" \
    "    [loop]for(int i=0;i<2;i++){\n" \
    "        z=behindDepth(sky,prior);\n" \
    "        if(z<=.997 || z>=.9999998)return false;\n" \
    "        flow=behindMotion(n,sky,z);\n" \
    "        q=p+.5+flow+delta;\n" \
    "        if(!inside(q) || length(flow-rot)>.025*size.x)return false;\n" \
    "        prior=oldZ[int2(q)];\n" \
    "        if(prior<=.997 || prior>=.9999998 || abs(prior-first)>max(.00004,.16*(1-first)))return false;\n" \
    "    }\n" \
    "    float zCheck=behindDepth(sky,prior);\n" \
    "    if(zCheck<=.997 || zCheck>=.9999998 ||\n" \
    "       length(behindMotion(n,sky,zCheck)-flow)>1.25)return false;\n" \
    "    float2 prev=p+.5+flow;\n" \
    "    if(!inside(prev))return false;\n" \
    "    int2 pos=int2(prev);\n" \
    "    float4 saved=oldPlate[pos];\n" \
    "    uint state=uint(round(saved.w*255));\n" \
    "    if((state>0 && state<24) || state>=30)return false;\n" \
    "    count=state>=24?state-23:0;\n" \
    "    if(count>=6)return false;\n" \
    "    float3 bg=state>=24?saved.rgb:previous[pos].rgb;\n" \
    "    // A dark exposure can attenuate a colorful surface. Check that it\n" \
    "    // actually can be explained by transmission. Don't subtract glints.\n" \
    "    float trans=saturate((dot(h,bg)+.001)/(dot(bg,bg)+.001));\n" \
    "    if(peak(bg)<.08 || peak(h-bg)>.09 || peak(abs(h-trans*bg))>.09)return false;\n" \
    "    // Preserve current terrain detail on transparent parts of the card.\n" \
    "    // Do not feed the newly estimated color back as an exposed sample.\n" \
    "    float3 detail=saturate(h/max(.25,trans));\n" \
    "    color=lerp(bg,detail,smoothstep(.42,.94,trans));\n" \
    "    return true;\n" \
    "}\n" \
    "// A blade may hide the hub for longer than the history window. Only\n" \
    "// interpolate sky from opposite sides of a confirmed sheet in this\n" \
    "// exposure. Stop at the first other surface. Never prolong the estimate\n" \
    "// by using it as an observation on the next frame.\n" \
    "bool acrossSheet(int2 p,float farZ,float3 h,out float3 color){\n" \
    "    color=h;\n" \
    "    const int2 axis[4]={int2(1,0),int2(0,1),int2(1,1),int2(1,-1)};\n" \
    "    int unit=max(1,int(round(size.x/512)));\n" \
    "    [loop]for(int i=0;i<4;i++){\n" \
    "        int2 dir=axis[i];\n" \
    "        float3 a=0,b=0;\n" \
    "        int left=0,right=0;\n" \
    "        [loop]for(int step=0;step<7;step++){\n" \
    "            int dist=unit<<step;\n" \
    "            int2 q=p-dir*dist,r=p+dir*dist;\n" \
    "            if(!left){\n" \
    "                if(!inside(q) || weapon[q].a>0)break;\n" \
    "                float d=rawDepth[q];\n" \
    "                if(d>=farZ){left=dist;a=scene[q].rgb;}\n" \
    "                else if((uint(round(localChoice[q]*255))&7)!=7)break;\n" \
    "            }\n" \
    "            if(!right){\n" \
    "                if(!inside(r) || weapon[r].a>0)break;\n" \
    "                float d=rawDepth[r];\n" \
    "                if(d>=farZ){right=dist;b=scene[r].rgb;}\n" \
    "                else if((uint(round(localChoice[r]*255))&7)!=7)break;\n" \
    "            }\n" \
    "            if(left && right){\n" \
    "                if(peak(abs(a-b))>.068 || min(a.r,min(a.g,a.b))<.29)break;\n" \
    "                float3 base=lerp(a,b,(float)left/(left+right));\n" \
    "                float trans=saturate(dot(h,base)/(dot(base,base)+.0001));\n" \
    "                if(peak(abs(h-trans*base))>.055)return false;\n" \
    "                color=base;\n" \
    "                return true;\n" \
    "            }\n" \
    "        }\n" \
    "    }\n" \
    "    return false;\n" \
    "}\n" \
    "// A rotating sliver need not share a plane with the rest of the disc.\n" \
    "// Look for the same exposed sky across the motion. Distinguish running\n" \
    "// off the viewport (negative radius) from hitting a depth discontinuity.\n" \
    "bool skyEdge(int2 p,int2 dir,float z,float farZ,bool close,out float3 sky,out int radius){\n" \
    "    sky=0;radius=0;\n" \
    "    int unit=max(1,int(round(size.x/1024)));\n" \
    "    [loop]for(int j=0;j<9;j++){\n" \
    "        int step=j==0?1:(unit<<(j-1));\n" \
    "        if(step>max(8.,size.x*.123))return false;\n" \
    "        int2 q=p+dir*step;\n" \
    "        if(!inside(q)){radius=-step;return false;}\n" \
    "        float sampleZ=rawDepth[q];\n" \
    "        if(weapon[q].a>0)return false;\n" \
    "        if(sampleZ>=farZ){\n" \
    "            sky=scene[q].rgb;radius=step;\n" \
    "            return min(sky.r,min(sky.g,sky.b))>.25;\n" \
    "        }\n" \
    "        if(sampleZ<meta[1].x || (uint(round(localChoice[q]*255))&96))return false;\n" \
    "        float other=clipDepth(sampleZ,meta[1].xy);\n" \
    "        if(close ? other>.78 : abs(other-z)>.30*(1-z))return false;\n" \
    "    }\n" \
    "    return false;\n" \
    "}\n" \
    "// On a validated lens change the previous finite depths cannot be\n" \
    "// compared directly, but a clear ray still maps through the new lens.\n" \
    "// A transparent part of a rotor card can write depth while transmitting\n" \
    "// the entire sky. Require its color to agree with a measured clear ray.\n" \
    "bool clearCard(int2 p,float z,float d,float2 rot,float3 h,uint code,uint state,float3 observed){\n" \
    "    if(state<1 || state>9 || !(code&128) || (code&96) ||\n" \
    "       d<meta[1].x || rigid[p]!=0 || abs(clipDepth(d,meta[1].xy)-z)>.000005)return false;\n" \
    "    bool nearClip=meta[2].x<=.12 && z<.72;\n" \
    "    if(!nearClip && (meta[0].w<=0 || z<.83 || z>=.992))return false;\n" \
    "    if(min(observed.r,min(observed.g,observed.b))<.38 || peak(abs(h-observed))>.052)return false;\n" \
    "    float2 n=(p+.5-jitter)/size*float2(2,-2)+float2(-1,1);\n" \
    "    float4 s=mul(rp,float4(n,z,1));\n" \
    "    float2 camera=(s.xy/max(.001,s.w)-n)*size*float2(.5,-.5);\n" \
    "    return s.w>.05 && (length(vectors[p]-camera)<3 || (meta[0].w>0 && (code&7)==5)) && length(camera-rot)>.14*size.x;\n" \
    "}\n" \
    "bool crossedSky(int2 p,float z,float d,float farZ,float2 rot,float3 h,\n" \
    "                uint code,uint state,float3 observed,bool outside,out float3 bg){\n" \
    "    bg=h;\n" \
    "    if((meta[0].z<=0 && meta[0].w<=0) || d<meta[1].x || d>=farZ ||\n" \
    "       abs(clipDepth(d,meta[1].xy)-z)>.000005 || (code&96) || (code&7)==7)return false;\n" \
    "    bool close=z<.72 && meta[2].x<=.12 && rigid[p]==0;\n" \
    "    if(!close && (z<.83 || z>=.992))return false;\n" \
    "    float2 v=vectors[p];\n" \
    "    float speed=length(v-rot);\n" \
    "    bool passing=(code&7)==5 || (code&128);\n" \
    "    if(!passing && speed<max(12.,size.x*(close?.021:.028)))return false;\n" \
    "    if(length(rot)>(meta[0].w>0?.13:.055)*size.x || peak(h)>(close?.96:.82))return false;\n" \
    "    // Inferred RGB is never treated as a measurement. For a blade\n" \
    "    // entering the screen, no prior ray exists. Require independent\n" \
    "    // motion and fresh, spatially separated sky observations instead.\n" \
    "    bool measured=state>0 && state<24;\n" \
    "    if(!measured && !outside)return false;\n" \
    "    if(measured){\n" \
    "        if(min(observed.r,min(observed.g,observed.b))<.25 ||\n" \
    "           peak(observed-h)<(close?.048:.15) || peak(h-observed)>.045)return false;\n" \
    "        float3 ratio=(h+.025)/(observed+.025);\n" \
    "        if(!close && peak(ratio)+peak(-ratio)>.22)return false;\n" \
    "    }\n" \
    "    bool blade=false;\n" \
    "    if(!close && speed>.075*size.x){\n" \
    "        float2 n=(p+.5-jitter)/size*float2(2,-2)+float2(-1,1);\n" \
    "        float4 s=mul(rp,float4(n,z,1));\n" \
    "        float2 camera=(s.xy/max(.001,s.w)-n)*size*float2(.5,-.5);\n" \
    "        blade=s.w>.5 && s.w<2 && length(camera-v)>.065*size.x;\n" \
    "    }\n" \
    "    if(!measured && !blade)return false;\n" \
    "    const int2 dirs[4]={int2(1,0),int2(0,1),int2(1,1),int2(1,-1)};\n" \
    "    float3 first=0;bool witness=false;\n" \
    "    [loop]for(int i=0;i<4;i++){\n" \
    "        float3 a,b;int x,y;\n" \
    "        bool left=skyEdge(p,dirs[i],z,farZ,close,a,x);\n" \
    "        if(!left && (!blade || x>=0))continue;\n" \
    "        bool right=skyEdge(p,-dirs[i],z,farZ,close,b,y);\n" \
    "        float3 now;\n" \
    "        if(left && right){\n" \
    "            if(x+y>max(12.,size.x*(blade?.21:close?.16:.105)) || peak(abs(a-b))>.092)continue;\n" \
    "            now=lerp(a,b,float(x)/(x+y));\n" \
    "        }else{\n" \
    "            // A sky sample on only one side never suffices at a real\n" \
    "            // obstruction. At the image border require two sight lines.\n" \
    "            if(!blade || (!left && !right) || min(x,y)>=0)continue;\n" \
    "            now=left?a:b;\n" \
    "            if(!measured && !witness){first=now;witness=true;continue;}\n" \
    "            if(!measured && peak(abs(first-now))>.055)continue;\n" \
    "        }\n" \
    "        if((measured && peak(abs(observed-now))>.075) || peak(now-h)<(close?.048:.155) || peak(h-now)>.04)continue;\n" \
    "        if(!close && peak(abs(h-now*saturate(dot(h,now)/(.0001+dot(now,now)))))>.09)continue;\n" \
    "        bg=measured?lerp(now,observed,.75):now;\n" \
    "        return true;\n" \
    "    }\n" \
    "    return false;\n" \
    "}\n" \
    "float4 separateSweep(int2 p,float z,float coverage,float3 h){\n" \
    "    // Never bank a reticle as clear sky or replace a lens with a plate.\n" \
    "    bool unmasked=weapon[p].a<=0;\n" \
    "    float2 center=p+.5-jitter, n=center/size*float2(2,-2)+float2(-1,1);\n" \
    "    float4 s=mul(rp,float4(n,1,1));\n" \
    "    float2 rot=(s.xy/max(.001,s.w)-n)*size*float2(.5,-.5);\n" \
    "    float2 back=p+.5+rot;\n" \
    "    bool valid=s.w>.5 && s.w<2 && length(rot)<(meta[0].w>0?.13:.105)*size.x && inside(back);\n" \
    "    float4 hist=valid?oldPlate[int2(back)]:0;\n" \
    "    uint state=uint(round(hist.a*255));\n" \
    "    float d=rawDepth[p],farZ=meta[1].y-2./16777215.;\n" \
    "    float4 tracked=0;\n" \
    "    bool lift=false,ground=false;\n" \
    "    float zOut=1;float2 flowOut=rot;float3 bgOut=hist.rgb;\n" \
    "    uint code=uint(round(localChoice[p]*255));\n" \
    "    bool disk=(code&7)==7;\n" \
    "    if(unmasked && d>=farZ && z>=.9999998){\n" \
    "        uint age=(state>=10 && state<24) || state>=30?9:state>=24?1:max(1,int(state)-1);\n" \
    "        tracked=float4(h,age/255.);\n" \
    "    }else if(unmasked && z>(disk?.79:.84) && z<.992 && d>meta[1].x && d<farZ && coverage<=.65 && !(code&96)){\n" \
    "        if(disk && s.w>.5 && s.w<2 && length(rot)<.145*size.x){\n" \
    "            float3 base;float behind;float2 flow;uint count;\n" \
    "            if(groundPlate(p,n,s,rot,h,base,behind,flow,count)){\n" \
    "                int2 pos=int2(p+.5+flow);\n" \
    "                float3 original=count?oldPlate[pos].rgb:previous[pos].rgb;\n" \
    "                tracked=float4(original,(24+count)/255.);\n" \
    "                ground=lift=true;zOut=behind;flowOut=flow;bgOut=base;\n" \
    "            }\n" \
    "        }\n" \
    "        if(!ground && state>0 && state<24){\n" \
    "            uint ticks=state<10?0:(state&7)-1;\n" \
    "            bool gate=disk || (planar(p,d,int2(3,0)) && planar(p,d,int2(0,3)));\n" \
    "            bool passing=(code&7)==5;\n" \
    "            bool thin=passing && (planar(p,d,int2(1,0)) || planar(p,d,int2(0,1)));\n" \
    "            float3 ratio=(h+.025)/(hist.rgb+.025);\n" \
    "            if(ticks<6 && (gate || thin) && min(hist.r,min(hist.g,hist.b))>=.20 &&\n" \
    "               all(h<=hist.rgb+.045) && peak(ratio)+peak(-ratio)<=.24){\n" \
    "                lift=disk || passing || (state>=2 && state<=9) || state>=18;\n" \
    "                tracked=float4(hist.rgb,((lift?18:10)+ticks)/255.);\n" \
    "            }\n" \
    "        }\n" \
    "        if(!lift && disk && (state<24 || state>=30) && s.w>.5 && s.w<2 && length(rot)<.145*size.x){\n" \
    "            float before=inside(back)?oldZ[int2(back)]:0;\n" \
    "            float3 sameFrame;\n" \
    "            if((before<.992 || before>=.9999998) && acrossSheet(p,farZ,h,sameFrame)){\n" \
    "                tracked=float4(sameFrame,30./255.);\n" \
    "                lift=true;bgOut=sameFrame;\n" \
    "            }\n" \
    "        }\n" \
    "    }\n" \
    "    if(unmasked && !lift && s.w>.5 && s.w<2 && z<.992 && coverage<=.65 && d<farZ){\n" \
    "        float3 clean;\n" \
    "        if(valid && clearCard(p,z,d,rot,h,code,state,hist.rgb)){\n" \
    "            tracked=float4(h,31./255.);\n" \
    "            lift=true;bgOut=h;\n" \
    "        }else if(crossedSky(p,z,d,farZ,rot,h,code,state,hist.rgb,!inside(back),clean)){\n" \
    "            tracked=float4(clean,31./255.);\n" \
    "            lift=true;bgOut=clean;\n" \
    "        }\n" \
    "    }\n" \
    "    nextPlate[p]=tracked;\n" \
    "    if(lift){taggedZ[p]=zOut;adjusted[p]=flowOut;}\n" \
    "    return float4(lift?bgOut:h,ground?2:lift?(tracked.a>30.5/255.?4:tracked.a>29.5/255.?3:1):0);\n" \
    "}\n"

// Alternating R8G8B8A8 histories. The recovered real scene, back buffer
// and native capture have already been taken. Only FG sees the separation.
static struct {
    ID3D11ShaderResourceView *in[2];
    ID3D11UnorderedAccessView *out[2];
    int disabled,valid;
    unsigned last;
} sweep;

static int sweep_init(void){
    if(sweep.disabled || sweep.in[1])return !sweep.disabled;
    for(int i=0;i<2;i++){
        if(!world_surface(g_w,g_h,DXGI_FORMAT_R8G8B8A8_UNORM,&sweep.in[i],&sweep.out[i])){
            for(int j=0;j<=i;j++){
                if(sweep.in[j])ID3D11ShaderResourceView_Release(sweep.in[j]);
                if(sweep.out[j])ID3D11UnorderedAccessView_Release(sweep.out[j]);
            }
            memset(&sweep,0,sizeof sweep);sweep.disabled=1;
            g_log("World 23 sweep history unavailable, retaining original FG scene");return 0;
        }
    }
    g_log("World 23 FG sky separation ready at %ux%u",g_w,g_h);
    return 1;
}
static ID3D11ShaderResourceView *sweep_view(void){
    return sweep.valid && sweep.last==g_n?sweep.in[g_n&1]:NULL;
}
