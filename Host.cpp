// PSP host glue for the TH14 runtime: the symbols the browser/Switch hosts provide.   STATUS: compiles, UNTESTED.
#include "Host.hpp"
#include <pspkernel.h>
#include <pspsuspend.h>
#include <psprtc.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <vector>
#include <algorithm>

namespace th14n {
double now_ms(){return double(sceKernelGetSystemTimeWide())/1000.0;}
void log(const char* format,...){
    char line[512];va_list a;va_start(a,format);std::vsnprintf(line,sizeof line,format,a);va_end(a);
    std::fprintf(stderr,"%s\n",line);
    if(std::FILE* f=std::fopen("th14-psp.log","a")){std::fprintf(f,"[%.1f] %s\n",now_ms(),line);std::fclose(f);}
}
// The PSP is a 32-bit machine: the runtime's 32-bit pointer slots hold real pointers.
std::uint32_t ptr32(const void* p){return std::uint32_t(reinterpret_cast<std::uintptr_t>(p));}
void* unptr32(std::uint32_t h){return reinterpret_cast<void*>(std::uintptr_t(h));}
void thread_setup(int,int){}

namespace {
struct Timer{void(*callback)(void*);void* data;double due;};
std::vector<Timer> timers;
double (*dummy)()=nullptr;
}
FrameCallback frame_callback=nullptr;void* frame_data=nullptr;
void run_due_timers(){
    const double now=now_ms();
    for(size_t i=0;i<timers.size();){
        if(timers[i].due<=now){auto t=timers[i];timers.erase(timers.begin()+i);t.callback(t.data);}else ++i;
    }
}
void add_timer(void(*cb)(void*),void* data,int delay){timers.push_back({cb,data,now_ms()+(delay>0?delay:0)});}
}

extern "C" {
double emscripten_get_now(void){return th14n::now_ms();}
size_t emscripten_get_heap_size(void){return 0;}
void th14_async_schedule_impl(void(*cb)(void*),void* data,int delay){th14n::add_timer(cb,data,delay);}
int th14_async_request_frames_impl(th14n::FrameCallback cb,void* data){th14n::frame_callback=cb;th14n::frame_data=data;return 1;}
int th11_browser_keyboard(void){return 0;}
void th11_reset_browser_keyboard(void){}
unsigned th14_clock_ticks(void){return unsigned(std::uint64_t(th14n::now_ms()));}
void th11_browser_frame(int,double,unsigned){}

// The PSP's MIPS32 core has no 64-bit atomics (std::atomic<uint64_t> needs libatomic). Single core for
// the game thread plus short-lived helpers: guard with an interrupt-disabled critical section.
#define ATOMIC8_BEGIN unsigned _i=sceKernelCpuSuspendIntr();
#define ATOMIC8_END sceKernelCpuResumeIntr(_i);
unsigned long long __atomic_load_8(const volatile void* p,int){ATOMIC8_BEGIN unsigned long long v=*static_cast<const volatile unsigned long long*>(p);ATOMIC8_END return v;}
void __atomic_store_8(volatile void* p,unsigned long long v,int){ATOMIC8_BEGIN *static_cast<volatile unsigned long long*>(p)=v;ATOMIC8_END}
unsigned long long __atomic_exchange_8(volatile void* p,unsigned long long v,int){ATOMIC8_BEGIN auto* q=static_cast<volatile unsigned long long*>(p);auto o=*q;*q=v;ATOMIC8_END return o;}
unsigned long long __atomic_fetch_add_8(volatile void* p,unsigned long long v,int){ATOMIC8_BEGIN auto* q=static_cast<volatile unsigned long long*>(p);auto o=*q;*q=o+v;ATOMIC8_END return o;}
bool __atomic_compare_exchange_8(volatile void* p,void* expected,unsigned long long desired,bool,int,int){
    ATOMIC8_BEGIN auto* q=static_cast<volatile unsigned long long*>(p);auto* e=static_cast<unsigned long long*>(expected);
    const bool ok=*q==*e;if(ok)*q=desired;else *e=*q;ATOMIC8_END return ok;}
}
