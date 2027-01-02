// Z. Fit only excess disparity slope in the smooth 2D basis.
// A box difference has endpoints b cells apart. Keep their coupling
// in the quadratic bound to let long slopes redistribute the correction.
// Camera distances use one-eye width fractions. Slopes are in cells.
#include "include/depth_field_warp.hlsl"

Texture2D<float> InputLine : register(t3);
Texture2D<float> InputRoom : register(t4);
Texture2D<float2> SystemIn : register(t5);
RWTexture2D<float2> SystemOut : register(u2);
RWTexture2D<float> Result : register(u0);
RWTexture2D<float> OutputRoom : register(u1);

static const float slope = 0.125f;
// Largest b is 63 at 2080 columns. Vertical tile <= 16*(64+2*62).
groupshared float values[3008];
groupshared float room[3008];

uint widthCells() {
    return 1u + 2u*((3u*cells.x)/200u);
}

int reflectCell(int i, int sizeCells) {
    uint j = uint(i < 0 ? -1-i : i) % uint(2*sizeCells);
    return min(int(j), 2*sizeCells-1-int(j));
}

float edgeFlux(float diff) {
    float s = diff*float(cells.x);
    // A legal edge exerts no force. SurfaceBond is frozen on the input.
    float target = clamp(s, -slope, slope);
    return SurfaceBond(s)*(s-target)/float(cells.x);
}

// K is the composition of two normalized box filters. During analysis
// also intersect the feasible intervals of every output sharing a control.
float2 lineFilter(uint center, uint pitch, bool analysis) {
    uint b = widthCells();
    float v = float(b)*values[center];
    float r = 0.0f;
    if (analysis) r = room[center];
    [loop] for (uint k=1u; k<b; ++k) {
        uint l=center-k*pitch, h=center+k*pitch;
        v += float(b-k)*(values[l]+values[h]);
        if (analysis) r = min(r, min(room[l],room[h]));
    }
    return float2(v/float(b*b),r);
}

void analyzeX(uint i, uint2 group) {
    uint r = widthCells()-1u;
    uint start = group.x*256u;
    [unroll] for (uint block=0u; block<2u; ++block) {
        uint j = i+block*256u;
        if (j<256u+2u*r && start+j<cells.x+2u*r) {
            int x = reflectCell(int(start+j)-int(r),int(cells.x));
            int y = int(group.y);
            {
                float d = Base[int2(x,y)];
                float a = d-Base[int2(max(0,x-1),y)];
                float b = d-Base[int2(min(x+1,int(cells.x)-1),y)];
                values[j] = edgeFlux(a)+edgeFlux(b);
                float low = max(-V2_SHIFT_LIMIT,DepthFieldFarShift(State[0].page));
                room[j] = max(0.0f,min(d-low,V2_SHIFT_LIMIT-d));
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (start+i<cells.x) {
        float2 pairResult = lineFilter(i+r,1u,true);
        uint2 p = uint2(start+i,group.y);
        Result[p] = pairResult.x;
        OutputRoom[p] = pairResult.y;
    }
}

void vertical(uint2 id, uint2 group, bool analysis) {
    uint r=widthCells()-1u;
    uint x=group.x*16u+id.x, start=group.y*64u;
    [loop] for (uint j=id.y; j<64u+2u*r; j+=16u) {
        if (x<cells.x && start+j<cells.y+2u*r) {
            int y=reflectCell(int(start+j)-int(r),int(cells.y));
            values[16u*j+id.x]=InputLine[int2(x,y)];
            if (analysis) room[16u*j+id.x]=InputRoom[int2(x,y)];
        }
    }
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint k=id.y; k<64u; k+=16u) {
        uint2 p=uint2(x,start+k);
        if (x<cells.x && start+k<cells.y) {
            float2 row=lineFilter((k+r)*16u+id.x,16u,analysis);
            if (analysis) {
                float b=float(widthCells());
                float radius=min(row.y,0.5f*slope*b/float(cells.x));
                SystemOut[p]=float2(-b*b*row.x,radius);
            } else {
                Result[p]=Base[p]+row.x;
            }
        }
    }
}

[numthreads(256,1,1)]
void ScaleX(uint i : SV_GroupIndex, uint3 g : SV_GroupID) { analyzeX(i,g.xy); }
[numthreads(16,16,1)]
void ScaleY(uint3 t : SV_GroupThreadID, uint3 g : SV_GroupID) { vertical(t.xy,g.xy,true); }
[numthreads(256,1,1)]
void SynthesizeX(uint i : SV_GroupIndex, uint3 group : SV_GroupID) {
    // One group per complete row. The host enforces cells.x <= 2080.
    // Use the existing tile twice as a ping-pong buffer. The final read
    // uses the same reflected triangular basis as the analysis.
    uint w=cells.x, b=widthCells(), pad=b-1u, y=group.y;
    float2 term[9];
    [unroll] for (uint j=0; j<9u; ++j) {
        uint x=i+j*256u;
        term[j]=SystemIn[uint2(min(x,w-1u),y)];
        if (x<w) values[x+pad]=0.0f;
    }
    GroupMemoryBarrierWithGroupSync();
    // Minimize z'(3I-S)z/2 - term.x'z over the coefficient box.
    // The projected iteration contracts by 2/3. 12 steps leave <1%
    // of the initial infinity-norm error, with no inter-frame state.
    [loop] for (uint pairIndex=0; pairIndex<6u; ++pairIndex) {
        [unroll] for (uint k=0; k<9u; ++k) {
            uint x=i+k*256u;
            if (x<w) {
                uint a=(x<b ? b-1u-x : x-b)+pad;
                uint h=(x+b>=w ? 2u*w-1u-x-b : x+b)+pad;
                room[x+pad]=clamp((values[a]+values[h]+term[k].x)/3.0f,-term[k].y,term[k].y);
            }
        }
        GroupMemoryBarrierWithGroupSync();
        [unroll] for (uint l=0; l<9u; ++l) {
            uint x=i+l*256u;
            if (x<w) {
                uint a=(x<b ? b-1u-x : x-b)+pad;
                uint h=(x+b>=w ? 2u*w-1u-x-b : x+b)+pad;
                values[x+pad]=clamp((room[a]+room[h]+term[l].x)/3.0f,-term[l].y,term[l].y);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (i<pad) {
        values[i]=values[2u*pad-1u-i];
        values[pad+w+i]=values[pad+w-1u-i];
    }
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint x=i; x<w; x+=256u) {
        Result[uint2(x,y)]=lineFilter(x+pad,1u,false).x;
    }
}
[numthreads(16,16,1)]
void SynthesizeY(uint3 t : SV_GroupThreadID, uint3 g : SV_GroupID) { vertical(t.xy,g.xy,false); }

