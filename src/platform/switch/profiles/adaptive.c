/* Optional Switch-only CPU experiment, independent of geometry selection.
 * No clock IPC, locks or file access on the frame producer. */
#include <switch.h>
#include "panel.h"
#include <pthread.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#define BASE_HZ 1020000000u
#define STEP_HZ 1224000000u
#define MAX_HZ 1326000000u
static const unsigned rates[]={BASE_HZ,STEP_HZ,MAX_HZ};
static _Atomic unsigned frames,quit;
_Atomic unsigned pace_stats[12]; /* enabled, hz, up, down, faults, result, fps x10, active, frames, overrides, focus, checks */
/* 250 ms samples before any write: stock, step, other, demand,
   external resets to stock, retries, observations under load, retries held. */
_Atomic unsigned pace_watch[8];
static unsigned retry_pending;
static _Atomic u64 scene_tick;
static pthread_t worker;
static int started;
static AppletHookCookie cookie;
static Mutex lock;
static ClkrstSession cpu;
static int opened,owned,blocked;
void __real_nv2a_host_frame_presented(u32,u32);
void __wrap_nv2a_host_frame_presented(u32 w,u32 h){
 atomic_fetch_add_explicit(&frames,1,memory_order_relaxed);
 __real_nv2a_host_frame_presented(w,h);
}
void pace_scene(int active){
 if(pace_stats[0])atomic_store(&scene_tick,active?armGetSystemTick():0);
}
static int ok(Result rc){
 if(R_SUCCEEDED(rc))return 1;
 pace_stats[4]++;pace_stats[5]=rc;blocked=1;return 0;
}
static void rate(int want){
 if(!opened)return;
 u32 hz=0;
 if(!ok(clkrstGetClockRate(&cpu,&hz)))return;
 pace_stats[1]=hz;
 if(owned && hz!=rates[owned]){
  owned=0;
  pace_stats[9]++;
  retry_pending=(hz==BASE_HZ);
  if(retry_pending)pace_watch[4]++;
 }
 if(!want)retry_pending=0;
 if(want==owned || (!owned && hz!=BASE_HZ))return;
 if(want && (blocked || appletGetFocusState()!=AppletFocusState_InFocus))return;
 if(!ok(clkrstSetClockRate(&cpu,rates[want])))return;
 unsigned previous=owned;
 owned=want;
 if(!ok(clkrstGetClockRate(&cpu,&hz)))return;
 pace_stats[1]=hz;
 if(hz==rates[want]){
  pace_stats[want>previous?2:3]++;
  if(retry_pending){pace_watch[5]++;retry_pending=0;}
 }else{
  owned=0;
  if(hz==BASE_HZ){retry_pending=1;pace_watch[4]++;}
  else if(previous && hz==rates[previous]){owned=previous;blocked=1;}
 }
}
static void focus(AppletHookType type,void* arg){
 (void)arg;
 if(type==AppletHookType_OnFocusState||type==AppletHookType_OnExitRequest){
  atomic_store(&scene_tick,0);
  mutexLock(&lock);if(owned)rate(0);mutexUnlock(&lock);
 }
}
static void *pace_run(void *arg){
 (void)arg;
 if(!ok(clkrstInitialize()))return NULL;
 if(!ok(clkrstOpenSession(&cpu,PcvModuleId_CpuBus,3))){clkrstExit();return NULL;}
 mutexLock(&lock);opened=1;rate(0);mutexUnlock(&lock);
 unsigned last=frames,slow=0,fast=0,seconds=0,demand=0;
 u64 anchor=armGetSystemTick();
 while(!quit){
  svcSleepThread(250000000);
  u64 now=armGetSystemTick(),tick=scene_tick;
  unsigned n=frames;
  static u64 last_frame;
  static unsigned prior;
  if(n!=prior){prior=n;last_frame=now;}
  int active=last_frame&&now-last_frame<57600000ull;
  (void)tick;
  pace_stats[8]=n;pace_stats[10]=appletGetFocusState();
  active=active&&panel_auto()&&pace_stats[10]==AppletFocusState_InFocus&&!quit;
  pace_stats[7]=active;
  mutexLock(&lock);
  if(active&&!blocked){
   u32 observed=0;
   if(ok(clkrstGetClockRate(&cpu,&observed))){
    pace_stats[1]=observed;
    pace_watch[observed==BASE_HZ?0:(observed==STEP_HZ||observed==MAX_HZ)?1:2]++;
    if(demand){
     pace_watch[3]++;if((observed==STEP_HZ||observed==MAX_HZ))pace_watch[6]++;
     /* Recover only a verified drop from our own boost to stock. Never take
        ownership of another clock profile or raise a failed clock request. */
     if(owned&&observed==BASE_HZ&&now-anchor<19200000ull)rate(demand);
    }
   }
  }
  if(!active||blocked){
   if(owned)rate(0);
   demand=retry_pending=slow=fast=seconds=0;anchor=now;last=n;
  }else if(now-anchor>=19200000ull){
   unsigned fps=(unsigned)((u64)(n-last)*192000000ull/(now-anchor));
   pace_stats[6]=fps;pace_stats[11]++;
   unsigned target=panel_cap();if(!target)target=30;
   unsigned load=panel_load();
   slow=fps>0&&fps+6<target*10?slow+1:0;
   fast=load>=target*11&&fps+6>=target*10?fast+1:0;
   if(demand)seconds++;else seconds=0;
   unsigned want=demand;
   if(slow>=2 && demand<2)want++;
   else if(demand && seconds>=25 && fast>=12)want--;
   if(want!=demand)slow=fast=seconds=0;
   if(demand&&pace_stats[1]==BASE_HZ)pace_watch[7]++;
   demand=want;
   rate(want);

   last=n;anchor=now;
  }
  mutexUnlock(&lock);
 }
 mutexLock(&lock);
 if(owned)rate(0);
 opened=0;clkrstCloseSession(&cpu);mutexUnlock(&lock);
 clkrstExit();return NULL;
}
static void stop_pace(void){
 if(!started)return;
 started=0;quit=1;pthread_join(worker,NULL);appletUnhook(&cookie);
}
void scrap_pace_start(void){
 if(started)return;
 pace_stats[0]=1;appletHook(&cookie,focus,NULL);
 if(pthread_create(&worker,NULL,pace_run,NULL)){appletUnhook(&cookie);pace_stats[4]++;return;}
 started=1;atexit(stop_pace);
}
void scrap_pace_stop(void){stop_pace();}
