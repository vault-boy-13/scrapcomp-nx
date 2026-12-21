#include <string.h>
#include "panel.h"
static int vis_ram(unsigned a,unsigned n){
 unsigned b=a&0x7fffffffu;
 return b>=0x10000u && n<=0x4000000u && b<=0x4000000u-n;
}
static float room_float(unsigned addr){
 unsigned u=MEM32(addr);float f;memcpy(&f,&u,4);return f;
}
static float lod_distance2(const float *c,const float *lo,const float *hi){
 float s=0;
 for(int i=0;i<3;i++){float d=c[i]<lo[i]?lo[i]-c[i]:c[i]>hi[i]?c[i]-hi[i]:0;s+=d*d;}
 return s;
}
#include "scene_policy.h"
#include "distance.h"
static DistanceFrame building_distance, ready_distance;
static unsigned char distance_busy;

int distance_read(DistanceFrame *out){
    if(__atomic_test_and_set(&distance_busy,__ATOMIC_ACQUIRE))return 0;
    *out=ready_distance;
    __atomic_clear(&distance_busy,__ATOMIC_RELEASE);
    return out->count!=0;
}

static void distance_publish(void){
    if(!__atomic_test_and_set(&distance_busy,__ATOMIC_ACQUIRE)){
        ready_distance=building_distance;
        __atomic_clear(&distance_busy,__ATOMIC_RELEASE);
    }
    building_distance.count=0;
    memcpy(building_distance.eye,scene_eye,sizeof building_distance.eye);
}

static void record_transition(const float *lo,const float *hi,unsigned nt,unsigned nv,float dist,float end){
    float width=fminf((panel_limits()>>56)*1000.f,end*.4f);
    if(!width||building_distance.count>=256)return;
    float start=end-width;
    if(dist<=start*start || dist>end*end)return;
    for(unsigned i=0;i<building_distance.count;i++){
        const DistanceBox *existing=&building_distance.boxes[i];
        if(existing->triangles==nt && existing->vertices==nv &&
           !memcmp(existing->lo,lo,sizeof existing->lo))return;
    }
    DistanceBox *box=&building_distance.boxes[building_distance.count++];
    memcpy(box->lo,lo,sizeof box->lo);
    memcpy(box->hi,hi,sizeof box->hi);
    box->triangles=nt;
    box->vertices=nv;
    float weight=fminf(1.f,(end-sqrtf(dist))/width);
    box->coverage=1+(unsigned)(63.f*weight*weight*(3.f-2.f*weight));
}

static void scene_transition(const SceneMesh *m,float d,float end){
 record_transition(m->lo,m->hi,m->triangles,m->vertices,d,end);
}
static void scene_frame(unsigned owner){
 unsigned kind=scene_select(owner);
 panel_scene(kind,MEM32(0x42a1b8),kind==1?1000:kind==2,scene_skips);
 scene_skips=0;
 distance_publish();
}
int scene_skip_model(unsigned obj){return scene_traffic(obj);}
