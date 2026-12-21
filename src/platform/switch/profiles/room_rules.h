/* Frame-local geometry. All coordinates come from the current disc layout. */
static const SceneBay *bay;
static float door_depth,door_u,door_y;
static unsigned sky_enabled,backdrop_level,room_kind;
static unsigned char backdrop_visible[128];
unsigned room_stats[12]; /* bay+1, radii, hidden rooms, geometry, models, backdrop, root, profile, doors, setting */

static unsigned room_profile(const SceneLayout *map,unsigned root){
    if(!map)return 0;
    if(map->profile && root<map->sectors && map->rooms[root].club)return 3;
    return map->profile;
}

static void room_begin(unsigned root,uint64_t settings){
    bay=NULL;
    memset(backdrop_visible,0,sizeof backdrop_visible);
    room_stats[0]=0;
    room_stats[8]=root;
    room_stats[9]=room_kind;
    room_stats[10]=scene_layout?scene_layout->bay_count:0;
    sky_enabled=(settings>>32)&1;
    backdrop_level=(settings>>40)&255;
    if(backdrop_level>3)backdrop_level=0;
    room_stats[11]=backdrop_level;
    if(!scene_ready)return;
    if(room_kind==1){
        for(unsigned i=0;i<scene_layout->bay_count;i++){
            const SceneBay *b=scene_layout->bays+i;
            float x=scene_eye[0]-b->x,y=scene_eye[1]-b->y,z=scene_eye[2]-b->z;
            float u=x*b->c-z*b->s,w=-x*b->s-z*b->c;
            if(w>0||w<b->back-512||u<b->left-512||u>b->right+512||
               y<b->bottom-512||y>b->top+512)continue;
            bay=b;door_u=u;door_y=y;door_depth=-w;
            room_stats[0]=i+1;
            float t=fminf(1.f,door_depth/4200.f);
            t=t*t*(3.f-2.f*t);
            float near=6000.f+2000.f*backdrop_level;
            float caps[]={near,near+6000.f,near+26000.f};
            for(unsigned j=0;j<3;j++)
                scene_radius[j]+=(fminf(scene_radius[j],caps[j])-scene_radius[j])*t;
            break;
        }
    }
    for(unsigned j=0;j<3;j++)room_stats[j+1]=(unsigned)scene_radius[j];
}

/* Reject only when every corner lies beyond the same side of the opening. */
static int bay_hidden(unsigned zone,const float *lo,const float *hi){
    if(!bay||door_depth<350.f||zone>=scene_layout->sectors||zone==bay->zone||
       MEM32(0x42a1b8)!=bay->zone)return 0;
    unsigned mask=15;
    for(unsigned i=0;i<8;i++){
        float x=((i&1)?hi[0]:lo[0])-bay->x;
        float y=((i&2)?hi[1]:lo[1])-bay->y;
        float z=((i&4)?hi[2]:lo[2])-bay->z;
        float w=-x*bay->s-z*bay->c;
        if(!(w>512.f))return 0;
        float t=door_depth/(door_depth+w);
        float u=door_u+t*(x*bay->c-z*bay->s-door_u),v=door_y+t*(y-door_y);
        mask&=(u<bay->left-300.f?1u:0)|(u>bay->right+300.f?2u:0)|
              (v<bay->bottom-300.f?4u:0)|(v>bay->top+300.f?8u:0);
        if(!mask)return 0;
    }
    return 1;
}

static int traffic_hidden(const float *pos){
    if(!bay||door_depth<300.f)return 0;
    float x=pos[0]-bay->x,y=pos[1]-bay->y,z=pos[2]-bay->z;
    float w=-x*bay->s-z*bay->c;
    if(!(w>0))return 0;
    float t=door_depth/(door_depth+w);
    float u=door_u+t*(x*bay->c-z*bay->s-door_u),v=door_y+t*(y-door_y);
    float pad=150.f+1700.f*t;
    return u<bay->left-pad||u>bay->right+pad||v<bay->bottom-pad||v>bay->top+pad;
}

static int room_dispatch(unsigned go,unsigned clip,unsigned z){
    if(!scene_ready||!scene_layout||go!=scene_owner||z>=scene_layout->sectors||
       MEM32(go+0x2020)!=scene_base||!scene_base||!MEM32(0x42a1b0)||
       !MEM32(0x436d5c)||!MEM32(0x3ddc38)||!MEM32(0x3ddab0)||MEM32(0x3ddab0)==2)return 0;
    unsigned root=MEM32(0x42a1b8),n=MEM32(0x42a130);
    if(root>=scene_layout->sectors||z==root||n<2||n>128||clip<0x42a1d8||
       clip>=0x42a1b8+32*n||(clip-0x42a1b8)%32||MEM32(clip)!=z)return 0;
    const SceneRoom *target=scene_layout->rooms+z;
    if(!target->count)return 0;
    if(room_kind==1){
        if(!scene_active(go)||target->exterior)return 0;
        if(bay_hidden(z,target->lo,target->hi)||
           lod_distance2(scene_eye,target->lo,target->hi)>scene_radius[2]*scene_radius[2]){
            ++room_stats[4];++scene_stats[8];scene_skips+=target->count;
            return 1;
        }
    }else if(target->exterior && backdrop_level && !scene_layout->rooms[root].exterior){
        for(unsigned i=1;i<n;i++){
            unsigned entry=0x42a1b8+i*32;
            if(entry!=clip&&MEM32(entry)==z)return 0;
        }
        float l=room_float(clip+4),b=room_float(clip+8),r=room_float(clip+16),t=room_float(clip+20);
        static const float limits[]={0,.01f,.35f,1.f};
        backdrop_visible[z]=l>=-1.001f&&r<=1.001f&&b>=-1.001f&&t<=1.001f&&
            l<r&&b<t&&(r-l)*(t-b)*.25f<=limits[backdrop_level];
    }
    return 0;
}
