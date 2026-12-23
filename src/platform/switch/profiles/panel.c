/* Switch game-side settings. This unit owns the UI, not the simulation. */
#include <switch.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "panel.h"
#include "../sd_diagnostics.h"
#define DIR "sdmc:/switch/scrapcomp-nx/"
enum {RES,AA,HUD,TRAFFIC,DETAIL,WALL,SKY,BAY,CPU,METER,CAP,FOG,LOCALITY,FADE,GLOW,SHADOW,OVERLAY,N};
enum { RECORD = N, MENU_ROWS };
typedef struct {unsigned magic,serial,v[N],check;} Preset;
static const unsigned presets[4][N]={
 {1,3,75,46,54,124,1,3,0,0,1,0,100,6,1,3,1},
 {0,3,75,40,54,156,1,2,1,0,1,0,100,16,1,3,1},
 {1,3,75,8,16,112,0,3,0,0,1,0,100,6,1,3,1},
 {1,3,75,12,46,124,1,3,1,0,1,0,0,6,1,3,1}
};
#define stock presets[profile]
static const unsigned low[N]={0,0,75,8,12,24,0,0,0,0,0,0,0,0,0,0,0};
static const unsigned high[N]={5,3,100,100,160,260,1,3,1,1,3,4,100,16,1,3,1};
static const unsigned step[N]={1,1,5,2,2,4,1,1,1,1,1,1,10,2,1,1,1};
static const unsigned res[][2]={{640,480},{854,480},{960,540},{1024,576},{1152,648},{1280,720}};
static const unsigned mul[]={4,5,6,8};
static const char *names[N]={"РАЗРЕШЕНИЕ","СГЛАЖИВАНИЕ","ШИРИНА HUD","ТРАНСПОРТ","ОБЪЕКТЫ","СТЕНЫ","ДАЛЬНИЙ ГОРОД","ФОН У ПОЛЯ","ПРОЦЕССОР","СЧЁТЧИК FPS","ЛИМИТ FPS","ДАЛЬНИЙ ФОН","ЛОКАЛЬНОСТЬ","ПЛАВНОСТЬ","СВЕЧЕНИЕ","ТЕНИ","ЗАТЕМНЕНИЕ"};
static const char *tips[N]={
 "ВНУТРЕННИЙ РЕНДЕР  /  ВЫВОД 1280X720",
 "SSAA  /  ВЫШЕ КАЧЕСТВО И НАГРУЗКА НА GPU",
 "75% ДЛЯ 4/3  /  100% БЕЗ КОРРЕКЦИИ",
 "РАДИУС КОРАБЛЕЙ И ЭФФЕКТОВ",
 "РАДИУС ОБЪЕКТОВ ИЛИ ОТСЕЧЕНИЕ ЗА ПРОЁМАМИ",
 "ДАЛЬНИЕ ФАСАДЫ И СИЛУЭТЫ",
 "ФОНОВЫЕ ЗДАНИЯ НА ГОРИЗОНТЕ",
 "ФОН ЗА СИЛОВЫМ ПОЛЕМ",
 "АВТО / 1020 / 1224 / 1326 МГЦ",
 "ПОКАЗЫВАТЬ ЧАСТОТУ КАДРОВ В ИГРЕ",
 "ЛИМИТ ВЫВОДА КАДРОВ", "ЦВЕТ ДАЛЬНЕГО ПЛАНА",
 "100% / ТОЛЬКО В ОБЛАСТЯХ ОТСЕЧЕНИЯ",
 "ШИРИНА ПЕРЕХОДА ОБЪЕКТОВ",
 "СЛОЖЕНИЕ СВЕТА В 3D", "ДАЛЬНОСТЬ ТЕНЕЙ / 1500 ИЛИ 3000",
 "ПОЛНОЭКРАННЫЙ СЛОЙ С ПРОЗРАЧНОСТЬЮ"};
static Preset saved;
static unsigned v[N],row,dirty,failed;
static PadState pad;
static int init,open,hide;
static _Atomic unsigned capture,auto_cpu,club_mask;
unsigned panel_club(void){return club_mask;}
static _Atomic uint64_t limits;
static uint64_t prior,repeating,repeatAt,start;
unsigned panel_draws;
static unsigned count,tenths,draws,ms10;
unsigned panel_status[20];
static unsigned hash(const Preset *p){
 unsigned x=0x75b13c7d^p->serial;
 for(int i=0;i<N;i++)x=(x^p->v[i])*16777619u;
 return x;
}
static unsigned profile;
static _Atomic unsigned features;
void panel_features(unsigned mask){features=mask;}
static const char *slot(unsigned n){
 static const char *paths[][2]={{DIR "global0.bin",DIR "global1.bin"},{DIR "out0.bin",DIR "out1.bin"},{DIR "orbit0.bin",DIR "orbit1.bin"},{DIR "dance0.bin",DIR "dance1.bin"}};
 return paths[profile][n&1];
}
static _Atomic unsigned world,zone_id,enabled,drops,load_fps,actual_w,actual_h;
static _Atomic unsigned limit_hz;
unsigned panel_world(void){return world;}
void panel_scene(unsigned kind,unsigned zone,unsigned active,unsigned skipped){
 zone_id=zone;enabled=active;drops=skipped;world=kind;
}
void panel_actual(unsigned w,unsigned h){actual_w=w;actual_h=h;}
float panel_outside(void){return enabled*.001f;}
unsigned panel_fog(void){return 0;}
unsigned panel_cap(void){return limit_hz;}
unsigned panel_load(void){return load_fps;}
void panel_wait(void){
 static uint64_t next,prev,work;
 static unsigned samples,old;
 uint64_t now=armGetSystemTick();
 unsigned cap=limit_hz;
 if(prev&&now>prev&&now-prev<19200000ull){
  work+=now-prev;
  if(++samples>=15){load_fps=(unsigned)(192000000ull*samples/work);work=samples=0;}
 }else{work=samples=0;load_fps=0;}
 if(!cap){next=0;old=0;prev=now;return;}
 uint64_t period=19200000ull/cap;
 if(old!=cap||!next||now>next+period){next=now;old=cap;}
 if(now<next)svcSleepThread((next-now)*1000000000ull/19200000ull);
 prev=armGetSystemTick();
 // A late frame must not shorten the following interval by a full refresh.
 if(prev>next+period/8)next=prev;
 next+=period;
}
static int valid(const Preset *p){
 if(p->magic!=0x314d4353||hash(p)!=p->check)return 0;
 for(unsigned i=0;i<N;i++)if(p->v[i]<low[i]||p->v[i]>high[i]||(p->v[i]-low[i])%step[i])return 0;
 return p->v[TRAFFIC]<=p->v[DETAIL]&&p->v[DETAIL]<=p->v[WALL];
}
static int read_slot(unsigned n,Preset *p){
 FILE *f=fopen(slot(n),"rb");if(!f)return 0;
 unsigned words[N+3];
 size_t count=fread(words,sizeof(unsigned),N+3,f);
 fclose(f);
 if(count==N+3){
  memcpy(p,words,sizeof *p);
  return valid(p);
 }
 if(count!=15 && count!=17)return 0;
 unsigned checksum=0x75b13c7d^words[1];
 for(unsigned i=2;i<count-1;i++)checksum=(checksum^words[i])*16777619u;
 if(checksum!=words[count-1])return 0;
 memcpy(p->v,stock,sizeof stock);
 memcpy(p,words,(count-1)*sizeof(unsigned));
 p->check=hash(p);
 return valid(p);
}
static void load_profile(unsigned kind){
 profile=kind;memset(&saved,0,sizeof saved);memcpy(saved.v,stock,sizeof stock);
 for(unsigned i=0;i<2;i++){Preset p;if(read_slot(i,&p)&&p.serial>saved.serial)saved=p;}
 if(!saved.serial){
  if(profile){memcpy(v,saved.v,sizeof v);return;}
  unsigned latest=0;
  if(saved.magic!=0x314d4353)for(unsigned i=0;i<2;i++){
   unsigned old[13];FILE *f=fopen(i?DIR "graphics1.bin":DIR "graphics0.bin","rb");
   if(!f)continue;
   int ok=fread(old,sizeof old,1,f)==1;fclose(f);
   if(!ok||old[0]!=0x314d4353||old[1]<=latest)continue;
   unsigned x=0x75b13c7d^old[1];for(int j=2;j<12;j++)x=(x^old[j])*16777619u;
   if(x!=old[12])continue;
   Preset p=saved;p.magic=old[0];memcpy(p.v,old+2,40);p.check=hash(&p);
   if(valid(&p)){saved=p;latest=old[1];}
  }
 }
 if(kind==1&&saved.v[DETAIL]==52&&!saved.serial)saved.v[DETAIL]=54;
 saved.v[FOG]=0;
 memcpy(v,saved.v,sizeof v);
}
static int save(void){
 Preset p={.magic=0x314d4353,.serial=saved.serial+1},q;
 memcpy(p.v,v,sizeof v);p.check=hash(&p);
 FILE *f=fopen(slot(p.serial),"wb");if(!f)return 0;
 int ok=fwrite(&p,sizeof p,1,f)==1;
 if(fclose(f)||!ok||!read_slot(p.serial,&q)||memcmp(&p,&q,sizeof p))return 0;
 saved=p;return 1;
}
// Preserve existing 0=off, 1=original profile values.
static const unsigned shadow_order[]={0,2,3,1},shadow_rank[]={0,3,1,2};
static _Atomic unsigned shadow_quality=3;
unsigned shadow_override; // 0=menu, 1..4=temporary modes for same-view tests
unsigned panel_shadows(void){
 unsigned q=__atomic_load_n(&shadow_override,__ATOMIC_RELAXED);
 return q>=1&&q<=4?q-1:shadow_quality;
}
static int visible_setting(unsigned i){
 if(i==SHADOW||i==RECORD)return 1;
 if(i==SKY && !(features&1))return 0;
 if(i==BAY && !(features&2))return 0;
 if(i==RES||i==AA||i==HUD||i==CPU||i==METER||i==CAP)return 1;
 if(profile==3)return i>=GLOW||i==BAY;
 if(profile==2)return i==DETAIL||i==BAY;
 return profile==1 && i<GLOW && i!=FOG && i!=LOCALITY;
}
static void publish(void){
 shadow_quality=shadow_rank[v[SHADOW]];
 club_mask=profile==3?(!v[GLOW]|(!v[OVERLAY]<<2)):0;
 limits=v[TRAFFIC]|((uint64_t)v[DETAIL]<<8)|((uint64_t)v[WALL]<<16)|((uint64_t)v[SKY]<<32)|((uint64_t)v[BAY]<<40)|((uint64_t)v[LOCALITY]<<48)|((uint64_t)v[FADE]<<56);
 limit_hz=((unsigned[]){0,30,45,60})[v[CAP]];auto_cpu=v[CPU];dirty=memcmp(saved.v,v,sizeof v)!=0;
 memcpy(panel_status+2,v,40);panel_status[15]=v[CAP];panel_status[16]=v[FOG];panel_status[14]=saved.serial;
}
int panel_auto(void){return auto_cpu;}
unsigned panel_hud(void){return init?v[HUD]:100;}
uint64_t panel_limits(void){return limits;}
void panel_size(unsigned *w,unsigned *h,unsigned *rw,unsigned *rh){
 *w=res[v[RES]][0];*h=res[v[RES]][1];
 *rw=(*w*mul[v[AA]]/4+1)&~1u;*rh=(*h*mul[v[AA]]/4+1)&~1u;
}
static void adjust(int dir){
 if(row==RECORD)return;
 if(row==SHADOW){
  int next=(int)shadow_rank[v[row]]+dir;
  if((unsigned)next<4)v[row]=shadow_order[next];
  return;
 }
 int x=(int)v[row]+dir*(int)step[row];
 if(x<(int)low[row]||x>(int)high[row])return;
 v[row]=x;
 if(row==TRAFFIC&&v[DETAIL]<v[TRAFFIC])v[DETAIL]=v[TRAFFIC];
 if(row==WALL&&v[DETAIL]>v[WALL])v[DETAIL]=v[WALL];
 if(v[TRAFFIC]>v[DETAIL])v[TRAFFIC]=v[DETAIL];
 if(v[WALL]<v[DETAIL])v[WALL]=(v[DETAIL]+3)&~3u;
}
void __real_padUpdate(PadState*);
void __wrap_padUpdate(PadState *p){
 __real_padUpdate(p);
 const u64 mask=HidNpadButton_L|HidNpadButton_R|HidNpadButton_Minus;
 if(p!=&pad&&(capture||(p->buttons_cur&mask)==mask)){
  p->buttons_cur=p->buttons_old=0;
  memset(p->sticks,0,sizeof p->sticks);
  memset(p->gc_triggers,0,sizeof p->gc_triggers);
 }
}
int __real_xbox_nx_pad_read(unsigned,uint16_t*,uint8_t*,int16_t*);
int __wrap_xbox_nx_pad_read(unsigned port,uint16_t *d,uint8_t *a,int16_t *t){
 int r=__real_xbox_nx_pad_read(port,d,a,t);
 if(r&&(capture||((*d&0x20)&&a[4]&&a[5]))){
  *d=0;memset(a,0,8);memset(t,0,8);
 }
 return r;
}
void panel_tick(void){
 uint64_t now=armGetSystemTick();
 if(!init){
  load_profile(world);publish();
  padInitializeDefault(&pad);init=1;start=now;
 }
 if(profile!=world){open=0;hide=0;row=0;load_profile(world);publish();}
 if(open&&!visible_setting(row))row=0;
 panel_status[17]=world;panel_status[18]=actual_w;panel_status[19]=actual_h;
 draws=panel_draws;panel_draws=0;
 ++count;
 if(now-start>=19200000ull){tenths=(unsigned)(count*192000000ull/(now-start));count=0;start=now;}
 ms10=tenths?100000/tenths:0;
 padUpdate(&pad);
 uint64_t b=padGetButtons(&pad),press=b&~prior,chord=HidNpadButton_L|HidNpadButton_R|HidNpadButton_Minus;
 prior=b;
 if(!open){
  if(!(b&(chord|HidNpadButton_A|HidNpadButton_B|HidNpadButton_X|HidNpadButton_Y|
          HidNpadButton_Left|HidNpadButton_Right|HidNpadButton_Up|HidNpadButton_Down)))capture=0;
  if((b&chord)==chord&&(press&chord)){
   open=1;capture=1;failed=hide=0;repeating=0;row=0;
  }
 }else{
  uint64_t dirs=b&(HidNpadButton_Left|HidNpadButton_Right|HidNpadButton_Up|HidNpadButton_Down);
  if(dirs!=repeating){repeating=dirs;repeatAt=now+6900000;}
  else if(dirs&&now>=repeatAt){press|=dirs;repeatAt=now+1900000;}
  hide=!!(b&HidNpadButton_Y);
  if(press&HidNpadButton_B){memcpy(v,saved.v,sizeof v);open=0;}
  else if(press&HidNpadButton_A){
   if(row==RECORD){
    unsigned seconds; ScrapDiagState status=scrap_diag_status(&seconds);
    if(status==SCRAP_DIAG_ACTIVE)scrap_diag_stop();
    else if(status!=SCRAP_DIAG_STOPPING)(void)scrap_diag_start();
   }else{failed=!save();if(!failed)open=0;}
  }
  else if(press&HidNpadButton_X){
   if(row==RECORD)scrap_diag_save_report();else memcpy(v,stock,sizeof v);
  }
  else if(press&HidNpadButton_Up)do{row=(row+MENU_ROWS-1)%MENU_ROWS;}while(!visible_setting(row));
  else if(press&HidNpadButton_Down)do{row=(row+1)%MENU_ROWS;}while(!visible_setting(row));
  else if(press&HidNpadButton_Left)adjust(-1);
  else if(press&HidNpadButton_Right)adjust(1);
  publish();
 }
 panel_status[0]=open;panel_status[1]=row;panel_status[12]=tenths;panel_status[13]=failed;
}
#include "paint.h"
