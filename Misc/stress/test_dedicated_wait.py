"""Run the production dedicated loop with deterministic clock/signal boundaries.

Catches fixed sleeps crossing tick deadlines, polling with connected clients,
extra sleeping after over-budget work, idle-only polling, and long-tick shutdown.
"""
from pathlib import Path
import os, subprocess, tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'Quake/main_sdl.c').read_text();a=s.index('\tif (isDedicated)',s.index('oldtime = Sys_DoubleTime();'));b=s.index('\n\telse\n\twhile (1)',a)
loop=s[a:b]
source=r'''
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <assert.h>
#include <string.h>
#include <setjmp.h>
#include <sys/time.h>
#define true 1
#define false 0
#define CLAMP(a,b,c) ((b)<(a)?(a):(b)>(c)?(c):(b))
#define q_min(a,b) ((a)<(b)?(a):(b))
#define PRESPAWN_DONE 0
#define _WIN32 1
typedef int qboolean;
typedef uint64_t Uint64;
static struct {float value;} sys_ticrate;
static struct {int active;} sv={1};
typedef struct {int active;void *netconnection;int sendsignon;} client_t;
static client_t clients[16];
static struct {int maxclients;client_t *clients;} svs={16,clients};
static int isDedicated=1,ticks,waits,precise_waits,quit,fastio,pumps;
static int spawned_clients,signing_on_clients,pending_reliable;
static double now,work,oversleep,quit_at,maxsleep,lastgap,packet_at;
static jmp_buf done;
static double Sys_DoubleTime(void){return now;}
static int Sys_HasDedicatedQuitRequest(void){return quit_at>0 && now>=quit_at;}
static void Sys_Quit(void){quit=1;longjmp(done,1);}
static void delay(double seconds){waits++;if(seconds>maxsleep)maxsleep=seconds;now+=seconds+oversleep;}
static void SDL_Delay(unsigned ms){delay(ms/1000.0);}
static int coarse_slop;
static void SDL_DelayNS(Uint64 ns){delay(ns/1e9);if(coarse_slop)now+=.001;}
static void SDL_DelayPrecise(Uint64 ns){assert(ns<=2000001);precise_waits++;delay(ns/1e9);}
static qboolean SV_HasSpawnedClients(void){return spawned_clients!=0;}
static qboolean SV_HasSigningOnClients(void){return signing_on_clients!=0;}
static qboolean NET_HasPendingReliable(void){return pending_reliable!=0;}
static qboolean SV_NeedsDedicatedFastIO(void){return fastio;}
static qboolean NET_WaitForServerActivity(double seconds){
 if(packet_at>0 && packet_at>=now && packet_at<=now+seconds){
  double dt=packet_at-now;packet_at=0;delay(dt);return true;
 }
 delay(seconds);if(coarse_slop)now+=.001;return false;
}
static void Host_DedicatedNetworkPump(void){pumps++;}
static void Host_Frame(double dt){lastgap=dt;now+=work;if(++ticks==4)longjmp(done,1);}
static void run(float rate,int spawned,int signing_on,int reliable,double framework,double overshoot,double stop){
 double time,oldtime=0,newtime;now=0;work=framework;oversleep=overshoot;quit_at=stop;ticks=waits=precise_waits=quit=pumps=0;maxsleep=lastgap=0;
 spawned_clients=spawned;signing_on_clients=signing_on;pending_reliable=reliable;
 sys_ticrate.value=rate;memset(clients,0,sizeof(clients));clients[0].active=spawned||signing_on;
 if(!setjmp(done)) {
'''+loop+r'''
 }
}
int main(void){
 /* Idle state: no spawned clients, no signon, no pending reliable -> coarse waits only, zero spin tail. */
 run(.05f,0,0,0,.0002,0,0);
 assert(ticks==4 && waits<=8 && precise_waits==0 && fabs(lastgap-.05)<.000001);
 run(.04f,0,0,0,.0002,0,0);
 assert(ticks==4 && waits==4 && precise_waits==0 && fabs(lastgap-.04)<.000001);
 run(.001f,0,0,0,0,0,0);
 assert(ticks==4 && waits==4 && precise_waits==0 && lastgap<.001001);
 run(.2f,0,0,0,0,0,.051);
 assert(quit && now<=.101 && ticks==0 && precise_waits==0 && maxsleep<=.050000001);
 /* Idle fast-IO wait: wakes early on a packet without disturbing tick deadlines, and bulk-waits without spinning when quiet. */
 coarse_slop=0;fastio=1;packet_at=0;
 run(.05f,0,0,0,.0002,0,0);
 assert(ticks==4 && waits<=8 && precise_waits==0 && pumps==0 && fabs(lastgap-.05)<.000001);
 packet_at=.012;
 run(.05f,0,0,0,.0002,0,0);
 assert(ticks==4 && precise_waits==0 && pumps==1 && fabs(lastgap-.05)<.000001);

 /* Signing-on state: keeps precise tail and early packet wakeup, absorbs coarse slop before deadline. */
 fastio=1;packet_at=0;coarse_slop=0;
 run(.05f,0,1,0,.0002,0,0);
 assert(ticks==4 && waits<=8 && precise_waits==4 && pumps==0 && fabs(lastgap-.05)<.000001);
 packet_at=.012;
 run(.05f,0,1,0,.0002,0,0);
 assert(ticks==4 && precise_waits==4 && pumps==1 && fabs(lastgap-.05)<.000001);
 coarse_slop=1;packet_at=0;
 run(.05f,0,1,0,0,0,0);
 assert(ticks==4 && precise_waits==4 && lastgap<.05001);
 /* Pending reliable fragments also stay on the non-idle precise path. */
 coarse_slop=1;
 run(.05f,0,0,1,0,0,0);
 assert(ticks==4 && precise_waits==4 && lastgap<.05001);

 /* Spawned state: keeps bulk wait + precise tail and tight tick deadlines. */
 fastio=0;coarse_slop=0;
 run(.05f,1,0,0,.0002,0,0);
 assert(ticks==4 && waits<=8 && precise_waits==4 && fabs(lastgap-.05)<.000001);
 run(.05f,1,0,0,.07,0,0);
 assert(waits<=2 && lastgap>=.069999999); // work already passed deadline
 run(.2f,1,0,0,0,0,.051);
 assert(quit && now<=.101 && ticks==0 && maxsleep<=.050000001);
 run(.001f,1,0,0,0,.0003,0);
 assert(ticks==4 && waits==4 && precise_waits==4 && lastgap<.001301);
 run(0,1,0,0,.0002,0,0);assert(waits==0 && ticks==4);
 run(-1,1,0,0,.0002,0,0);assert(waits==0 && ticks==4);
 coarse_slop=1;
 run(.05f,1,0,0,0,0,0);
 assert(ticks==4 && precise_waits==4 && lastgap<.05001);
 puts("dedicated wait: PASS (idle, signing-on, spawned, deadlines, work, oversleep, shutdown, fast-io)");
}
'''
with tempfile.TemporaryDirectory(prefix='qssm-dedicated-wait-') as tmp:
 p=Path(tmp);(p/'test.c').write_text(source)
 subprocess.run([os.environ.get('CC','cc'),'-std=c99','-O2','-fsanitize=undefined',str(p/'test.c'),'-lm','-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],check=True)
