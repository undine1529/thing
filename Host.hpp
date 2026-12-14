#pragma once
namespace th14n {
using FrameCallback=int(*)(double,void*);   // EM_BOOL (*)(double,void*)
extern FrameCallback frame_callback;extern void* frame_data;
void run_due_timers();
void add_timer(void(*)(void*),void*,int);
}
extern "C" {
int th14_async_request_frames_impl(th14n::FrameCallback,void*);
}
