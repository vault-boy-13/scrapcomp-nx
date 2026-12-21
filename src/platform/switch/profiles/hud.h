unsigned surface_probe[16];
/* HUD-only viewport correction for the Xbox's 4:3 screen coordinates.
   Keep the middle of the display invariant and restore the viewport after
   each batch. PVIDEO, perspective geometry and sampled scene copies stay full. */
unsigned surface_frame[1025][8],surface_pending[1025][8];
unsigned hud_stats[12];
unsigned hud_log[128][8],hud_pending[128][8];
static DkScissor hud_prev;
/* Read only small screen quads. Unknown layouts fall back to the clipped path. */
static unsigned hud_quad(const Nv2aRawBatch *b){
 if(b->vertex_count!=4||(b->index_count!=4&&b->index_count!=6)||!(b->attr_present&1))return 0;
 float xyzw[16];
 if(b->attr_native&1){
  if(b->direct[0].type!=2||b->direct[0].size<2||!b->direct[0].ptr)return 0;
  for(unsigned i=0;i<4;i++)memcpy(xyzw+4*i,(const unsigned char*)b->direct[0].ptr+i*b->direct[0].stride,8);
 }else if(b->gather_packed)b->gather_packed(b->first_vertex,4,1,xyzw);
 else if(b->attrs){
  unsigned step=b->attr_packed?__builtin_popcount(b->attr_present&~b->attr_native):NV2A_RAW_ATTRS;
  for(unsigned i=0;i<4;i++)memcpy(xyzw+4*i,b->attrs+4*i*step,8);
 }else return 0;
 float l=700,r=-64,t=550,h=-64;
 for(unsigned i=0;i<4;i++){
  float x=xyzw[i*4],y=xyzw[i*4+1];
  if(!(x>=-64&&x<=704&&y>=-64&&y<=544))return 0;
  if(x<l)l=x;
  if(x>r)r=x;
  if(y<t)t=y;
  if(y>h)h=y;
 }
 if(r<=2||h<=2||l>=r||t>=h)return 0;
 if(l<=2&&r>=638)return t<=2&&h>=478?5:0;
 if(r-l>570||h-t>440)return 0;
 if((t>=300&&r<=192)||(h<=156&&r<=200))return 1;
 if((t>=300&&l>=448)||(h<=156&&l>=400))return 2;
 if((l+r)*.5f>=415&&h<=156)return 2;
 /* Center panels share screen coordinates with text and effects that
    are not single quads. Scale only the anchored corner widgets. */
 return 0;
}
static unsigned hud_begin(const Nv2aRawBatch *b,const Image *color, const TextureStage *tex,bool depth_only){
 extern unsigned panel_draws;
 ++panel_draws;
 static unsigned depth_count;
 static bool corners,previous;
 if(panel_draws==1){previous=corners;corners=false;}
 if(panel_draws==1)depth_count=0;
 const uint32_t *r=b->regs;
 unsigned z=r[0x30c/4],write=r[0x35c/4];
 if(color->main_view && surface_pending[0][1]<1024){
  unsigned *q=surface_pending[++surface_pending[0][1]];
  q[0]=panel_draws;q[1]=b->tex_va[0];q[2]=b->tex_va[1];q[3]=b->index_count;
  q[4]=b->vertex_count;q[5]=r[0x1720/4];q[6]=b->first_vertex;
  q[7]=b->xform|(!!z<<4)|(!!write<<5)|(!!depth_only<<6)|(!!r[0x304/4]<<7)|
       (r[0x354/4]<<8)|(r[0x308/4]?1u<<24:0);
 }
 if(color->main_view&&z&&write)++depth_count;
 if(!depth_only&&panel_hud()!=100){
  unsigned *q=hud_pending[panel_draws%128];
  q[0]=panel_draws;q[1]=b->xform+10*z+100*write+1000*color->main_view+10000*!!r[0x304/4]+100000*tex[0].render_target;
  q[2]=tex[0].source.width*10000+tex[0].source.height;
  q[3]=b->index_count;q[4]=r[0x354/4];q[5]=b->attr_present;
  q[6]=bound_scissor.x*10000+bound_scissor.width;q[7]=bound_scissor.y*10000+bound_scissor.height;
 }
 unsigned percent=panel_hud();

 if(percent==100||!color->main_view||!xbox_video_widescreen())return 0;
 hud_prev=bound_scissor;
 unsigned W=color->width,H=color->height;
 // Xbox subviews for the radar and the comms display. Include depth and mask passes.
 if(hud_prev.y>H/2&&hud_prev.width<W/3&&hud_prev.height<H/3){
  if(hud_prev.x<W/4){corners=true;return 1;}
  if(hud_prev.x>W/2){corners=true;return 2;}
 }
 if(depth_only||depth_count<8||b->xform!=2||!z||r[0x354/4]!=0x207)return 0;
 for(int i=0;i<4;i++)if(tex[i].render_target)return 0;
 if(hud_prev.width==W&&hud_prev.height==H){
  if(!tex[0].source.width||tex[0].source.width<=4)return 0;
  unsigned region=hud_quad(b);
  if(!region||region==5){hud_stats[11]++;return 0;}
  if((previous||corners)&&b->attr_present==537)return region;
 }
 return 0;
}
static void hud_part(const Image *color,unsigned mode){
 unsigned W=color->width,H=color->height,p=panel_hud();
 unsigned x=hud_prev.x,y=hud_prev.y,end=x+hud_prev.width,bottom=y+hud_prev.height;
 unsigned pivot=mode==1?48:592;

 float ratio=p*.01f,off=(float)W*pivot/640.f*(1.f-ratio);
 unsigned l=(unsigned)(off+x*ratio+.5f),right=(unsigned)(off+end*ratio+.5f);
 DkScissor clip={l,y,right-l,bottom-y};
 bind_scissor(&clip);
 DkViewport vp={off,0,W*ratio,H,0,1};
 dkCmdBufSetViewports(commands,0,&vp,1);
 hud_stats[6+mode]++;
}
static void hud_end(const Image *color){
 bind_scissor(&hud_prev);
 DkViewport vp={0,0,color->width,color->height,0,1};
 dkCmdBufSetViewports(commands,0,&vp,1);
}
unsigned club_stats[4];
static bool club_skip(const Nv2aRawBatch *b){
 unsigned mask=panel_club();
 if(!mask||panel_world()!=3||b->surface.width!=640)return false;
 const uint32_t *r=b->regs;
 if(r[0x35c/4]&&r[0x30c/4])return false;
 if(!r[0x304/4]||r[0x32c/4])return false;
 unsigned src=r[0x344/4],dst=r[0x348/4];
 if((mask&1)&&b->xform!=2&&dst==1&&(src==1||src==0x302)){
  ++club_stats[0];return true;
 }
 if((mask&4)&&b->xform==2&&src==0x302&&dst==0x303&&hud_quad(b)==5){
  for(unsigned i=0;i<4;i++)if(b->tex_va[i]&&find(&colors,b->tex_va[i]))return false;
  ++club_stats[2];return true;
 }
 return false;
}

