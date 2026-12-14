// PSP entry point for the TH14 runtime.                                             STATUS: compiles, UNTESTED.
// Drives the runtime's frame callback once per vblank and maps PSP buttons to the DirectInput scancodes
// the runtime's keyboard map expects.
#include "Host.hpp"
#include <pspkernel.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <psppower.h>
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>

PSP_MODULE_INFO("TH14", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER|PSP_THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);     // everything except 1 MB for the kernel/threads (tune after measuring)

extern "C" {
int th11_initialize();
void th11_loop_start();
void th11_loop_stop();
int th11_save_scores();
const char* th11_error();
void th11_key(unsigned scan,unsigned down);
}
namespace th14n{double now_ms();void log(const char*,...);}

namespace {
volatile bool running=true;
int exit_callback(int,int,void*){running=false;return 0;}
int callback_thread(SceSize,void*){
    const int id=sceKernelCreateCallback("exit",exit_callback,nullptr);sceKernelRegisterExitCallback(id);sceKernelSleepThreadCB();return 0;
}
void setup_callbacks(){const int t=sceKernelCreateThread("cb",callback_thread,0x11,0xFA0,0,nullptr);if(t>=0)sceKernelStartThread(t,0,nullptr);}

struct Map{unsigned psp;unsigned scan;};
// DirectInput scancodes (Z 2c, X 2d, shift 2a, esc 01, enter 1c, arrows c8/d0/cb/cd).
constexpr Map map[]={
    {PSP_CTRL_CROSS,0x2c},   // shoot / confirm
    {PSP_CTRL_CIRCLE,0x2d},  // bomb / cancel
    {PSP_CTRL_LTRIGGER,0x2a},// focus (slow)
    {PSP_CTRL_RTRIGGER,0x2a},
    {PSP_CTRL_START,0x01},   // pause / back
    {PSP_CTRL_SELECT,0x1c},
    {PSP_CTRL_SQUARE,0x1d},  // Ctrl: skip dialogue
    {PSP_CTRL_UP,0xc8},{PSP_CTRL_DOWN,0xd0},{PSP_CTRL_LEFT,0xcb},{PSP_CTRL_RIGHT,0xcd},
};
unsigned held_scans[256];
void poll_input(){
    SceCtrlData pad;sceCtrlPeekBufferPositive(&pad,1);
    unsigned buttons=pad.Buttons;
    if(pad.Lx<64)buttons|=PSP_CTRL_LEFT;if(pad.Lx>192)buttons|=PSP_CTRL_RIGHT;
    if(pad.Ly<64)buttons|=PSP_CTRL_UP;if(pad.Ly>192)buttons|=PSP_CTRL_DOWN;
    unsigned now[256]{};
    for(const auto& m:map)if(buttons&m.psp)now[m.scan]=1;
    for(unsigned s=0;s<256;++s)if(now[s]!=held_scans[s]){th11_key(s,now[s]);held_scans[s]=now[s];}
}
}

int main(int,char** argv){
    setup_callbacks();
    scePowerSetClockFrequency(333,333,166);
    sceCtrlSetSamplingCycle(0);sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    // Game folder = the folder the EBOOT was started from (th14.dat, thbgm.dat must be next to it).
    std::string dir=argv&&argv[0]?argv[0]:"";const auto slash=dir.find_last_of('/');
    if(slash!=std::string::npos)chdir(dir.substr(0,slash).c_str());
    th14n::log("Touhou 14 PSP: starting");
    if(access("th14.dat",F_OK)!=0){th14n::log("th14.dat not found next to EBOOT.PBP");sceKernelDelayThread(3000000);return 1;}
    SDL_Init(SDL_INIT_EVENTS|SDL_INIT_JOYSTICK);
    if(!th11_initialize()){th14n::log("init failed: %s",th11_error());sceKernelDelayThread(3000000);return 1;}
    th11_loop_start();
    while(running){
        poll_input();
        th14n::run_due_timers();
        if(th14n::frame_callback){if(!th14n::frame_callback(th14n::now_ms(),th14n::frame_data))th14n::frame_callback=nullptr;}
        else sceDisplayWaitVblankStart();
    }
    th11_loop_stop();th11_save_scores();
    sceKernelExitGame();return 0;
}
