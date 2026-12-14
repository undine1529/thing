// PSP (libpspgu) replacement for the upstream GLES3 portable/sdl/Renderer.hpp.
// Public API is kept identical so the TH14 runtime (GraphicsDevice, Application,
// AnmRenderer) compiles unchanged; the private section is GE-specific.
#pragma once
#include <SDL3/SDL.h>
#include "GraphicsState.hpp"
#include <array>
#include <cstdint>
#include <map>
#include <vector>
#include <string>

struct ImDrawData;
namespace touhou::sdl {
// Match th11::u32/i32 (plain unsigned int / int): newlib's uint32_t is unsigned long.
using u32=unsigned int;using i32=int;using u8=uint8_t;
using namespace touhou::graphics;
struct Surface {u32 handle=0,width=0,height=0;PixelFormat format=PixelFormat::Bgra8;u32 pitch=0;u8* data=nullptr;u32 size=0,version=0;};
struct Viewport {u32 x=0,y=0,width=640,height=480;float min=0,max=1;};
struct Statistics {u32 calls=0,batches=0,uploadBytes=0,readBytes=0,frames=0,presentations=0,bufferReplacements=0,bufferSubUpdates=0,vertexUploadBytes=0,directBytes=0,copiedBytes=0,layoutSetups=0,textureBinds=0,framebufferBinds=0,programCompiles=0,genericBatches=0,resamples=0;};
struct State {
    PipelineState pipeline{};
    std::array<std::array<float,16>,4> matrix{};
    Viewport viewport{};u32 texture=0,target=0,depth=0,stride=0;VertexAttributes layout{};
    State();
};
class Renderer : public StateCommands {
public:
    using Resolve=Surface(*)(void*,u32);
    Statistics stats{};State state{};bool defer=false;
    Renderer(int version,Resolve,void*);~Renderer();
    bool initialize();void flush();void discard();bool commit();
    PipelineState& pipeline() override { return state.pipeline; }
    void transform(MatrixKind,const void*);void viewport(const Viewport&);
    void draw(Topology primitive,u32 count,const void*,u32 stride,const void* indices=nullptr,IndexType indexFormat=IndexType::UInt16);
    void draw_batch(u32 count,const void*,u32 stride);
    void clear(u32 flags,u32 color,float depth,u32 stencil,const i32* rects=nullptr,u32 count=0);
    void copy(u32 source,const i32* rect,u32 target,const i32* point);
    bool resample(u32,const i32*,u32,const i32*,const float*,u32,u32);
    void read(u32);void release(u32);void present(u32);void prepare(u32);
    void render_imgui(const ::ImDrawData*,u32){} // thprac overlay: not on PSP
    const char* error()const{return failure.c_str();}
    const float* alpha_boundaries()const{return alphaBoundaries.data();}
    SDL_Window* native_window()const{return nullptr;} // the PSP has no window
    int version;Resolve resolve;void* owner;
private:
    struct Texture {u32 version=~0u,width=0,height=0;void* data=nullptr;u32 lastUsed=0,bytes=0;};
    std::map<u32,Texture> textures;
    std::array<float,256> alphaBoundaries{};
    std::string failure;
    bool started=false,ready=false;u32 pending=0;
    float scale=1.f,offsetX=0.f;
    // Draws to any surface other than the screen need render-to-texture, which
    // is not implemented yet; they are counted and logged once.
    u32 skippedTargets=0,skippedPrimitives=0,skippedCombiners=0,skippedClears=0,skippedCopies=0,skippedResamples=0,skippedArena=0;
    u32 frameIndex=1,textureBytes=0;   // LRU clock and total texture RAM in use
    void evict_textures();
    // Batching: the game's own batching (draw_batch) is passed straight through.
    void begin_frame();
    void issue(const State&,Topology,u32 count,const void* data,u32 stride,const void* index,IndexType,const void* instance,u32 instanceBytes);
    Texture* upload(u32 handle);
    void apply_state(const State&,bool world,bool textured);
};
Renderer* current();void set_current(Renderer*);
}

extern "C" {
const touhou::sdl::Statistics* sdl_stats();
void sdl_defer(int);
int sdl_commit();
const char* sdl_error();
int sdl_version();
double sdl_ticks();
}
