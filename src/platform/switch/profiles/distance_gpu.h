#include "distance.h"
static DistanceFrame distance_frame;
static bool distance_loaded, distance_projected;
static float distance_matrix[16], distance_offset[2];
unsigned distance_stats[4];

static void distance_begin(void){
    distance_loaded=false;
    distance_projected=false;
    distance_frame.count=0;
}

static bool distance_world(const Nv2aRawBatch *batch){
    if(panel_world()!=1 || batch->xform!=1 || !panel_outside())return false;
    if(!distance_loaded){
        distance_loaded=true;
        if(!distance_read(&distance_frame))return false;
    }
    if(!distance_frame.count)return false;
    float m[16],off[4];
    memcpy(m,batch->composite,sizeof m);
    memcpy(off,batch->vp_offset,sizeof off);
    // A world-space batch maps the camera position to the projection origin.
    for(unsigned row=0;row<4;row++){
        if(row==2)continue;
        float *axis=m+4*row;
        float delta=axis[3], norm=0;
        for(unsigned j=0;j<3;j++){
            delta+=axis[j]*distance_frame.eye[j];
            norm+=axis[j]*axis[j];
        }
        if(!(norm>0 && delta*delta<norm*4096.f*4096.f))return false;
        if(row==3 && (norm<.94f || norm>1.06f))return false;
    }
    if(!distance_projected){
        memcpy(distance_matrix,m,sizeof m);
        memcpy(distance_offset,off,sizeof distance_offset);
        distance_projected=true;
        ++distance_stats[0];
    }
    return true;
}

static bool matches_bounds(const Nv2aRawBatch *batch,const DistanceBox *box){
    if(!batch->vertex_count || !(batch->attr_native&1) ||
       batch->direct[0].type!=2 || batch->direct[0].size<3 || !batch->direct[0].ptr)return false;
    for(unsigned sample=0;sample<3;sample++){
        unsigned index=(batch->vertex_count-1)*sample/2;
        float pos[3];
        memcpy(pos,batch->direct[0].ptr+index*batch->direct[0].stride,sizeof pos);
        for(unsigned j=0;j<3;j++)
            if(!(pos[j]>=box->lo[j]-2.f && pos[j]<=box->hi[j]+2.f))return false;
    }
    return true;
}

static bool distance_fade(const Nv2aRawBatch *batch,const Image *color){
    if(!color->main_view || !distance_world(batch) || !(panel_limits()>>56))return false;
    unsigned coverage=64;
    for(unsigned i=0;i<distance_frame.count;i++){
        const DistanceBox *box=&distance_frame.boxes[i];
        if(!box->coverage)continue;
        bool exact=box->triangles*3==batch->index_count && box->vertices==batch->vertex_count;
        if(!exact && !matches_bounds(batch,box))continue;
        if(!exact)++distance_stats[3];
        if(coverage!=64)return false;
        coverage=box->coverage;
    }
    if(coverage>=64)return false;
    static const unsigned char bayer[64]={
        0,32,8,40,2,34,10,42,48,16,56,24,50,18,58,26,
        12,44,4,36,14,46,6,38,60,28,52,20,62,30,54,22,
        3,35,11,43,1,33,9,41,51,19,59,27,49,17,57,25,
        15,47,7,39,13,45,5,37,63,31,55,23,61,29,53,21};
    uint32_t pattern[32];
    for(unsigned y=0;y<8;y++){
        unsigned bits=0;
        for(unsigned x=0;x<8;x++)if(bayer[y*8+x]<coverage)bits|=1u<<x;
        pattern[y]=pattern[y+8]=pattern[y+16]=pattern[y+24]=bits*0x01010101u;
    }
    dkCmdBufSetPolygonStipple(commands,pattern);
    ++distance_stats[2];
    return true;
}
