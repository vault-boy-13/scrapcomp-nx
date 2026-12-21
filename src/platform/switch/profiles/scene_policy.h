/* Render-thread selection. All tables are generated from the local disc. */
#include "panel.h"
#include <string.h>
typedef struct {
    float lo[3],hi[3];
    unsigned adjacent[4],count,exterior,known,club;
} SceneRoom;
typedef struct {
    int zone;
    unsigned triangles,vertices;
    float lo[3],hi[3];
    unsigned tier,vista,sky,rank;
} SceneMesh;
typedef struct {
    unsigned zone;
    float x,y,z,s,c,left,right,bottom,top,back;
} SceneBay;
typedef struct {
    const char *name;
    unsigned meshes,sectors,profile,keys,limit[3],portals;
    const SceneRoom *rooms;
    const SceneMesh *surfaces;
    const SceneBay *bays;
    unsigned bay_count,backdrop;
} SceneLayout;
#include "scene_tables.inc"

static const SceneLayout *scene_layout;
static unsigned scene_owner,scene_base,scene_count,scene_zones,scene_seen[4];
static unsigned scene_skips,scene_ready;
static float scene_eye[3],scene_radius[3];
unsigned scene_stats[12]; /* profile, map+1, meshes, zones, reloads, rejects, meshes/traffic/rooms skipped */
static const SceneMesh *scene_key(const SceneLayout *map,unsigned p){
    if(!vis_ram(p,0x1c4))return NULL;
    int z=(int)MEM32(p+0x1ac);
    unsigned nt=MEM32(p+0x1b4),nv=MEM32(p+0x1c0),lo=0,hi=map->keys;
    while(lo<hi){
        unsigned i=(lo+hi)/2;
        const SceneMesh *key=map->surfaces+i;
        if(key->zone==z && key->triangles==nt && key->vertices==nv)return key;
        if(key->zone<z || (key->zone==z && (key->triangles<nt ||
            (key->triangles==nt && key->vertices<nv))))lo=i+1;
        else hi=i;
    }
    return NULL;
}
static void scene_reset(void){
    scene_owner=scene_base=scene_ready=scene_skips=0;
    scene_layout=NULL;
    scene_stats[0]=scene_stats[1]=0;
    panel_features(0);
    panel_scene(0,0,0,0);
}
static int scene_active(unsigned obj);
#include "room_rules.h"
static unsigned scene_select(unsigned obj){
    if(!vis_ram(obj,0x2028))return 0;
    unsigned count=MEM32(obj+0x2008), zones=MEM32(obj+0x201c), base=MEM32(obj+0x2020);
    if(obj!=scene_owner || base!=scene_base || count!=scene_count || zones!=scene_zones){
        scene_owner=obj;scene_count=count;scene_zones=zones;scene_base=base;
        scene_layout=NULL;scene_skips=0;
        scene_stats[1]=0;scene_stats[2]=count;scene_stats[3]=zones;++scene_stats[4];
        for(unsigned i=0;i<sizeof scene_layouts/sizeof *scene_layouts;i++){
            const SceneLayout *map=scene_layouts+i;
            /* An unpartitioned world may omit the extra global bucket. */
            if(count!=map->meshes || (zones!=map->sectors+1 && (zones || map->sectors)))continue;
            unsigned matched=0;
            for(unsigned k=0;k<count;k++){
                if(scene_key(map,MEM32(obj+8+4*k)))++matched;
            }
            scene_stats[9]=matched;
            if(matched*10<count*9){++scene_stats[5];break;}
            scene_layout=map;scene_stats[1]=i+1;break;
        }
    }
    memset(scene_seen,0,sizeof scene_seen);
    unsigned root=MEM32(0x42a1b8);
    unsigned kind=room_kind=room_profile(scene_layout,root);
    scene_stats[0]=kind;
    panel_features(scene_layout?((kind==1?1:0)|
        (scene_layout->bay_count||scene_layout->backdrop?2:0)):0);
    uint64_t settings=panel_limits();
    scene_ready=kind && settings && panel_world()==kind;
    for(unsigned j=0;j<3;j++){
        scene_eye[j]=room_float(0x3dfb04+4*j);
        if(!(fabsf(scene_eye[j])<1.e7f))scene_ready=0;
        unsigned limit=kind?scene_layout->limit[j]:0;
        scene_radius[j]=1000.f*(limit?limit:(unsigned)((settings>>(j*8))&(j==2?65535:255)));
    }
    if(scene_radius[0]>scene_radius[1]||scene_radius[1]>scene_radius[2])scene_ready=0;
    room_begin(root,settings);
    return kind;
}
static int scene_active(unsigned obj){
    return scene_ready && obj==scene_owner && scene_layout && !MEM32(0x3dd9c0) &&
        MEM32(0x3ddab0) && MEM32(0x3ddab0)!=2 && MEM32(0x436d5c) && MEM32(0x3ddc38) &&
        !MEM32(0x4297ac) && !MEM32(0x429764) && MEM32(obj+0x2020)==scene_base;
}
static void scene_transition(const SceneMesh*,float,float);
static int scene_surface(unsigned owner,unsigned p){
    if(!scene_ready||owner!=scene_owner||!scene_layout)return 0;
    const SceneMesh *mesh=scene_key(scene_layout,p);
    if(!mesh)return 0;
    if(mesh->rank && (unsigned)mesh->zone<scene_layout->sectors &&
       backdrop_visible[mesh->zone] && backdrop_level>=mesh->rank){
        ++room_stats[7];++scene_skips;++scene_stats[6];return 1;
    }
    if(room_kind!=1||!scene_active(owner)||(sky_enabled&&mesh->sky))return 0;
    if(!bay_hidden(mesh->zone,mesh->lo,mesh->hi)){
        float end=scene_radius[mesh->tier];
        if(mesh->vista)end=fmaxf(end,scene_radius[2]*.7666667f);
        float d=lod_distance2(scene_eye,mesh->lo,mesh->hi);
        if(d<=end*end){
            scene_transition(mesh,d,end);
            return 0;
        }
    }else ++room_stats[5];
    ++scene_skips;++scene_stats[6];return 1;
}

static int scene_traffic(unsigned p){
    if(!scene_active(scene_owner)||room_kind!=1||!vis_ram(p,0x1e4))return 0;
    float pos[3],d=0;
    for(unsigned j=0;j<3;j++){
        pos[j]=room_float(p+8+j*4);
        float x=pos[j]-scene_eye[j];
        if(!(fabsf(x)<1.e7f))return 0;
        d+=x*x;
    }
    int outside=traffic_hidden(pos);
    if(!outside && d<=scene_radius[0]*scene_radius[0])return 0;
    unsigned res=MEM32(p+0x124);
    if(!vis_ram(res,12))return 0;
    unsigned a=MEM32(res+4);
    if(!vis_ram(a,80))return 0;
    char path[80];
    for(unsigned i=0;i<sizeof path;i++){
        unsigned ch=MEM8(a+i);
        if(!ch){path[i]=0;break;}
        if(ch<32||ch>126||i+1==sizeof path)return 0;
        if(ch=='\\')ch='/';
        path[i]=(ch>='A'&&ch<='Z')?ch+32:ch;
    }
    if(strncmp(path,"models/",7))return 0;
    if(outside&&!strncmp(path,"models/vehicles/outtraffic/",27)){
        ++room_stats[6];
    }else{
        if(d<=scene_radius[0]*scene_radius[0])return 0;
        const char *type=path+7;
        if(d<=scene_radius[1]*scene_radius[1] &&
           strncmp(type,"vehicles/",9)&&strncmp(type,"gfx/",4)&&
           strncmp(type,"effects/",8)&&strncmp(type,"weapons/",8)&&
           strncmp(type,"chars/",6)&&strncmp(type,"items/",6))return 0;
    }
    ++scene_skips;++scene_stats[7];return 1;
}

static int scene_portal(unsigned go,unsigned clip,unsigned z){
 if(room_dispatch(go,clip,z))return 1;
 if(!scene_ready||!scene_layout||go!=scene_owner||room_kind!=2||MEM32(go+0x2020)!=scene_base||!scene_layout->portals||
    z>=scene_layout->sectors||scene_layout->rooms[z].exterior||!scene_layout->rooms[z].known||
    !MEM32(0x42a1b0)||!MEM32(0x436d5c)||!MEM32(0x3ddc38)||
    MEM32(0x3ddab0)==2||!MEM32(0x3ddab0)||!MEM32(clip+28))return 0;
 unsigned root=MEM32(0x42a1b8),n=MEM32(0x42a130);
 if(root>=scene_layout->sectors||n<2||n>128||z==root)return 0;
 if(!scene_layout->rooms[root].known||scene_layout->rooms[root].exterior||
    clip<0x42a1d8||clip>=0x42a1b8+n*32||MEM32(clip)!=z)return 0;
 for(unsigned i=1;i<n;i++){
  unsigned ptr=0x42a1b8+i*32;
  if(ptr!=clip&&MEM32(ptr)==z)return 0;
 }
 float l=room_float(clip+4),b=room_float(clip+8),r=room_float(clip+16),t=room_float(clip+20);
 if(!(l>=-1.001f&&r<=1.001f&&b>=-1.001f&&t<=1.001f&&l<r&&b<t))return 0;
 float eye[3];
 for(int i=0;i<3;i++){eye[i]=room_float(0x3dfb04+4*i);if(!(fabsf(eye[i])<1e7f))return 0;}
 float d2=lod_distance2(eye,scene_layout->rooms[z].lo,scene_layout->rooms[z].hi);
 float detail=scene_radius[1];
 if(detail<12000.f)return 0;
 /* Only the low end of Objects allows adjacent rooms to disappear.
    Screen area is a bound on the opening, not an occlusion query. */
 int adjacent=(scene_layout->rooms[root].adjacent[z/32]&(1u<<(z%32)))!=0;
 float aggressive=fmaxf(0.f,(36000.f-detail)/24000.f);
 float radius=detail*.125f;
 float area_limit=.022f+.098f*aggressive;
 if(adjacent && (!aggressive || MEM32(clip+28)!=1))return 0;
 float frac=(r-l)*(t-b)*.25f;
 if(detail>=160000.f||d2<=radius*radius||frac>area_limit||r-l>.35f+.5f*aggressive||t-b>.45f+.55f*aggressive){
  return 0;
 }
 unsigned bit=1u<<(z%32);
 if(!(scene_seen[z/32]&bit)){
  scene_seen[z/32]|=bit;
  scene_skips+=scene_layout->rooms[z].count;
  ++scene_stats[8];
 }
 return 1;
}
