/* Store physical dimensions separately from the Xbox shader coordinate space.
   Only the 640-wide game framebuffer is scaled. Leave movie and shadow targets alone. */
static unsigned base_w=640,base_h=480,sample_w=640,sample_h=480;
static Image resolved;
static void panel_resize(void){
 unsigned w,h,rw,rh;panel_size(&w,&h,&rw,&rh);
 if(base_w==w&&base_h==h&&sample_w==rw&&sample_h==rh)return;
 drain();dkQueueWaitIdle(queue);
 TargetList *lists[]={&colors,&depths};
 for(unsigned j=0;j<2;j++){
  TargetList *l=lists[j];
  for(unsigned i=0;i<l->count;i++){
   Image *a=&l->items[i].image;
   if(!a->main_view)continue;
   DkImageFormat f=a->format;
   dkMemBlockDestroy(a->memory);
   *a=make_image(rw,rh,f,DkImageFlags_UsageRender|(j?0:DkImageFlags_Usage2DEngine));
   a->main_view=true;
  }
 }
 if(resolved.memory){dkMemBlockDestroy(resolved.memory);resolved=(Image){0};}
 sample_w=rw;sample_h=rh;base_w=w;base_h=h;
 bound_color=bound_depth=0;invalidate_fixed_draw_state();
 texture_table.images=NULL;texture_table.bound=false;
 fprintf(stderr,"[panel] base=%ux%u render=%ux%u\n",w,h,rw,rh);
}
static unsigned panel_x(const Image *a,unsigned x){
 return a->main_view?(x*a->width+320)/640:x;
}
static unsigned panel_y(const Image *a,unsigned y){
 return a->main_view?(y*a->height+240)/480:y;
}
static void panel_composite(Image *out){
 unsigned w,h;
 if(!panel_draw(&w,&h))return;
 static uint32_t cpu_pixels[PANEL_W*PANEL_H];
 panel_pixels(cpu_pixels,w,h);
 unsigned size=w*h*4;
 reserve(size+256);
 void *dst;
 DkCopyBuf src={.addr=upload(size,256,&dst)};
 memcpy(dst,cpu_pixels,size);
 DkImageRect rect={24,(SCREEN_H-h)/2,0,w,h,1};
 DkImageView view;
 dkImageViewDefaults(&view,&out->image);
 dkCmdBufBarrier(commands,DkBarrier_Full,0);
 dkCmdBufCopyBufferToImage(commands,&src,&view,&rect,0);
 dkCmdBufBarrier(commands,DkBarrier_Full,DkInvalidateFlags_Image);
}
static Image *panel_resolve(Image *a){
 if(!a||!a->main_view||(a->width==base_w&&a->height==base_h))return a;
 if(!resolved.memory)resolved=make_image(base_w,base_h,a->format,DkImageFlags_Usage2DEngine);
 DkImageRect from={0,0,0,a->width,a->height,1},to={0,0,0,base_w,base_h,1};
 DkImageView src,dst;
 dkImageViewDefaults(&src,&a->image);dkImageViewDefaults(&dst,&resolved.image);
 dkCmdBufBarrier(commands,DkBarrier_Full,0);
 dkCmdBufBlitImage(commands,&src,&from,&dst,&to,DkBlitFlag_FilterLinear,0);
 return &resolved;
}
