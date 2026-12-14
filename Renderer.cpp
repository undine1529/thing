// PSP (libpspgu) backend for touhou::sdl::Renderer.            STATUS: compiles, UNTESTED.
//
// What works on paper (needs on-device / PPSSPP verification):
//  - draws into the display framebuffer (surface 1 = the game's "screen") at 480x272, uniformly
//    scaled and centred; pre-transformed ("screen") vertices go through GE through-mode,
//    world vertices through the GE transform with the game's D3D matrices
//  - D3D-style state -> GE state: depth, blend, alpha test, linear fog, texture function
//  - textures: converted to RGBA8888, stretched to a power of two <= 512 (GE limits), cached by version
// Not implemented yet (logged once, drawing is skipped / no-op):
//  - render-to-texture (any target other than surface 1), copy(), resample(), read()
//  - line/point topologies, per-component colour masks, exotic combiner ops
#include "Renderer.hpp"
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspgum.h>
#include <psputils.h>
#include <malloc.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace touhou::sdl {
namespace {
constexpr int BUF_W=512,SCR_W=480,SCR_H=272;
constexpr u32 SCREEN=1;
constexpr std::array<float,16> identity{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
Renderer* active=nullptr;
unsigned int __attribute__((aligned(16))) displayList[131072]; // 512 KB
constexpr u32 ARENA_BYTES=4u<<20;
u8* arena=nullptr;u32 arenaUsed=0;
bool guInitialised=false;

struct GuVertex {float u,v;u32 color;float x,y,z;}; // GU_TEXTURE_32BITF|GU_COLOR_8888|GU_VERTEX_32BITF
constexpr int VTYPE=GU_TEXTURE_32BITF|GU_COLOR_8888|GU_VERTEX_32BITF;

void log_once(u32& flag,const char* what){if(!flag){std::fprintf(stderr,"[th14-psp] unsupported: %s\n",what);}++flag;}
u32 abgr(u32 argb){return (argb&0xff00ff00u)|((argb>>16)&0xffu)|((argb&0xffu)<<16);} // D3D ARGB -> GU ABGR
u32 pow2(u32 v){u32 p=8;while(p<v&&p<512)p<<=1;return p;}
std::array<float,16> multiply(const std::array<float,16>& a,const std::array<float,16>& b){ // row-vector: v*a*b
    std::array<float,16> r{};
    for(int i=0;i<4;++i)for(int j=0;j<4;++j){float s=0;for(int k=0;k<4;++k)s+=a[i*4+k]*b[k*4+j];r[i*4+j]=s;}
    return r;
}
// D3D clip z is [0,w]; the GE expects [-w,w]. Applied after the game's projection (row-vector form).
constexpr std::array<float,16> zFix{1,0,0,0, 0,1,0,0, 0,0,2,0, 0,0,-1,1};

int gu_compare(Compare c){
    switch(c){case Compare::Never:return GU_NEVER;case Compare::Less:return GU_LESS;case Compare::Equal:return GU_EQUAL;
    case Compare::LessEqual:return GU_LEQUAL;case Compare::Greater:return GU_GREATER;case Compare::NotEqual:return GU_NOTEQUAL;
    case Compare::GreaterEqual:return GU_GEQUAL;default:return GU_ALWAYS;}
}
// The PSP blend unit takes different factor sets for source and destination.
void gu_factor(BlendFactor f,bool source,int& mode,unsigned& fix){
    fix=0;
    switch(f){
    case BlendFactor::Zero:mode=GU_FIX;fix=0x000000;return;
    case BlendFactor::One:mode=GU_FIX;fix=0xffffff;return;
    case BlendFactor::SourceAlpha:mode=GU_SRC_ALPHA;return;
    case BlendFactor::InverseSourceAlpha:mode=GU_ONE_MINUS_SRC_ALPHA;return;
    case BlendFactor::DestinationAlpha:mode=GU_DST_ALPHA;return;
    case BlendFactor::InverseDestinationAlpha:mode=GU_ONE_MINUS_DST_ALPHA;return;
    case BlendFactor::SourceColor:mode=source?GU_SRC_ALPHA:GU_SRC_COLOR;return;               // source side: approximation
    case BlendFactor::InverseSourceColor:mode=source?GU_ONE_MINUS_SRC_ALPHA:GU_ONE_MINUS_SRC_COLOR;return;
    case BlendFactor::DestinationColor:mode=source?GU_DST_COLOR:GU_SRC_ALPHA;return;          // dest side: approximation
    case BlendFactor::InverseDestinationColor:mode=source?GU_ONE_MINUS_DST_COLOR:GU_ONE_MINUS_SRC_ALPHA;return;
    default:mode=GU_SRC_ALPHA;return;
    }
}
int gu_equation(BlendEquation e){
    switch(e){case BlendEquation::Subtract:return GU_SUBTRACT;case BlendEquation::ReverseSubtract:return GU_REVERSE_SUBTRACT;
    case BlendEquation::Minimum:return GU_MIN;case BlendEquation::Maximum:return GU_MAX;default:return GU_ADD;}
}
// Texture storage. 4444 halves RAM versus 8888 (define TH14_TEX_8888 to get full quality back).
#ifdef TH14_TEX_8888
constexpr int TEX_PSM=GU_PSM_8888;constexpr u32 TEX_BPP=4;
inline void store_texel(void* base,size_t i,u32 r,u32 g,u32 b,u32 a){u8* o=static_cast<u8*>(base)+i*4;o[0]=u8(r);o[1]=u8(g);o[2]=u8(b);o[3]=u8(a);}
#else
constexpr int TEX_PSM=GU_PSM_4444;constexpr u32 TEX_BPP=2;
inline void store_texel(void* base,size_t i,u32 r,u32 g,u32 b,u32 a){
    static_cast<uint16_t*>(base)[i]=uint16_t(((r*15+127)/255)|(((g*15+127)/255)<<4)|(((b*15+127)/255)<<8)|(((a*15+127)/255)<<12));}
#endif
constexpr u32 TEX_BUDGET=12u<<20;   // evict least-recently-used textures above this (tune on device)
// One source pixel as RGBA, any format the game's surfaces use.
void fetch(const Surface& s,u32 x,u32 y,u8& r,u8& g,u8& b,u8& a){
    const u8* p=s.data+size_t(y)*s.pitch;r=g=b=0;a=255;uint16_t n;
    switch(s.format){
    case PixelFormat::Bgra8:case PixelFormat::Bgrx8:p+=x*4;b=p[0];g=p[1];r=p[2];a=s.format==PixelFormat::Bgra8?p[3]:255;break;
    case PixelFormat::Bgr8:p+=x*3;b=p[0];g=p[1];r=p[2];break;
    case PixelFormat::Rgb565:std::memcpy(&n,p+x*2,2);b=((n&31)*255+15)/31;g=((n>>5&63)*255+31)/63;r=((n>>11)*255+15)/31;break;
    case PixelFormat::Xrgb1555:case PixelFormat::Argb1555:std::memcpy(&n,p+x*2,2);b=((n&31)*255+15)/31;g=((n>>5&31)*255+15)/31;r=((n>>10&31)*255+15)/31;
        a=s.format==PixelFormat::Argb1555?(n&0x8000?255:0):255;break;
    case PixelFormat::Argb4444:std::memcpy(&n,p+x*2,2);a=(n>>12&15)*17;r=(n>>8&15)*17;g=(n>>4&15)*17;b=(n&15)*17;break;
    case PixelFormat::Alpha8:r=g=b=255;a=p[x];break;
    case PixelFormat::Luminance8:r=g=b=p[x];break;
    case PixelFormat::LuminanceAlpha8:r=g=b=p[x*2];a=p[x*2+1];break;
    default:r=255;g=0;b=255;a=255;break; // unsupported format: magenta
    }
}
}

State::State(){for(auto& m:matrix)m=identity;}
Renderer* current(){return active;}void set_current(Renderer* r){active=r;}
Renderer::Renderer(int v,Resolve r,void* p):version(v),resolve(r),owner(p){}
Renderer::~Renderer(){for(auto& t:textures)std::free(t.second.data);if(active==this)active=nullptr;}

bool Renderer::initialize(){
    if(!guInitialised){
        arena=static_cast<u8*>(memalign(64,ARENA_BYTES));
        if(!arena){failure="vertex arena allocation failed";return false;}
        sceGuInit();
        constexpr int fb=BUF_W*SCR_H*4;
        sceGuStart(GU_DIRECT,displayList);
        sceGuDrawBuffer(GU_PSM_8888,reinterpret_cast<void*>(0),BUF_W);
        sceGuDispBuffer(SCR_W,SCR_H,reinterpret_cast<void*>(fb),BUF_W);
        sceGuDepthBuffer(reinterpret_cast<void*>(2*fb),BUF_W);
        sceGuOffset(2048-SCR_W/2,2048-SCR_H/2);
        sceGuViewport(2048,2048,SCR_W,SCR_H);
        sceGuDepthRange(0,65535);
        sceGuScissor(0,0,SCR_W,SCR_H);
        sceGuEnable(GU_SCISSOR_TEST);
        sceGuFrontFace(GU_CW);
        sceGuDisable(GU_CULL_FACE);
        sceGuShadeModel(GU_SMOOTH);
        sceGuFinish();sceGuSync(0,0);
        sceDisplayWaitVblankStart();
        sceGuDisplay(GU_TRUE);
        guInitialised=true;
    }
    // The upstream measures how the host's RGBA8 conversion rounds alpha (GLES shader detail). The GE
    // has no such step; boundaries are the identity mapping.
    for(u32 i=0;i<256;++i)alphaBoundaries[i]=(float(i)-.5f)/255.f;
    ready=true;set_current(this);return true;
}

void Renderer::begin_frame(){
    if(started)return;
    sceGuStart(GU_DIRECT,displayList);
    const auto s=resolve(owner,SCREEN);
    if(s.width&&s.height){scale=float(SCR_H)/float(s.height);offsetX=(float(SCR_W)-float(s.width)*scale)*.5f;}
    arenaUsed=0;started=true;
}

void Renderer::transform(MatrixKind kind,const void* p){auto& m=state.matrix[u32(kind)];if(std::memcmp(m.data(),p,64))std::memcpy(m.data(),p,64);}
void Renderer::viewport(const Viewport& v){state.viewport=v;}

Renderer::Texture* Renderer::upload(u32 handle){
    const auto s=resolve(owner,handle);
    if(!s.handle||!s.width||!s.height||!s.data)return nullptr;
    auto& t=textures[handle];
    if(t.version==s.version&&t.data){t.lastUsed=frameIndex;return &t;}
    const u32 pw=pow2(s.width),ph=pow2(s.height);
    if(!t.data||t.width!=pw||t.height!=ph){
        std::free(t.data);textureBytes-=t.bytes;
        t.bytes=pw*ph*TEX_BPP;t.data=memalign(16,t.bytes);t.width=pw;t.height=ph;
        if(t.data)textureBytes+=t.bytes;else t.bytes=0;
    }
    if(!t.data){t.version=~0u;return nullptr;}
    // Stretch (box filter when shrinking) onto the power-of-two texture. Column spans are computed once.
    static u32 xs0[512],xs1[512];
    for(u32 x=0;x<pw;++x){xs0[x]=u32(u64(x)*s.width/pw);xs1[x]=std::max(xs0[x]+1,u32(u64(x+1)*s.width/pw));}
    for(u32 y=0;y<ph;++y){
        const u32 y0=u32(u64(y)*s.height/ph),y1=std::max(y0+1,u32(u64(y+1)*s.height/ph));
        for(u32 x=0;x<pw;++x){
            u32 sr=0,sg=0,sb=0,sa=0,n=0;u8 r,g,b,a;
            for(u32 yy=y0;yy<y1&&yy<s.height;++yy)for(u32 xx=xs0[x];xx<xs1[x]&&xx<s.width;++xx){fetch(s,xx,yy,r,g,b,a);sr+=r;sg+=g;sb+=b;sa+=a;++n;}
            if(!n)n=1;store_texel(t.data,size_t(y)*pw+x,sr/n,sg/n,sb/n,sa/n);
        }
    }
    sceKernelDcacheWritebackRange(t.data,t.bytes);
    stats.uploadBytes+=s.size;t.version=s.version;t.lastUsed=frameIndex;return &t;
}
// Called only when the GE is idle (after sceGuSync). Never evicts anything used this frame.
void Renderer::evict_textures(){
    while(textureBytes>TEX_BUDGET){
        auto victim=textures.end();
        for(auto it=textures.begin();it!=textures.end();++it)
            if(it->second.data&&it->second.lastUsed<frameIndex&&(victim==textures.end()||it->second.lastUsed<victim->second.lastUsed))victim=it;
        if(victim==textures.end())break;
        textureBytes-=victim->second.bytes;std::free(victim->second.data);textures.erase(victim);
    }
}
void Renderer::prepare(u32 h){if(h!=SCREEN)upload(h);}

void Renderer::apply_state(const State& d,bool world,bool textured){
    const auto& p=d.pipeline;
    if(p.depthTest){sceGuEnable(GU_DEPTH_TEST);sceGuDepthFunc(gu_compare(p.depthCompare));}else sceGuDisable(GU_DEPTH_TEST);
    sceGuDepthMask(p.depthWrite?0:1);
    if(p.blend){
        int sm,dm;unsigned sf,df;gu_factor(p.sourceBlend,true,sm,sf);gu_factor(p.destinationBlend,false,dm,df);
        sceGuEnable(GU_BLEND);sceGuBlendFunc(gu_equation(p.blendEquation),sm,dm,sf,df);
    }else sceGuDisable(GU_BLEND);
    if(p.alphaTest){sceGuEnable(GU_ALPHA_TEST);sceGuAlphaFunc(gu_compare(p.alphaCompare),int(p.alphaReference&255),0xff);}else sceGuDisable(GU_ALPHA_TEST);
    if(world&&p.fog&&p.fogMode==FogMode::Linear&&p.fogNear!=p.fogFar){sceGuEnable(GU_FOG);sceGuFog(p.fogNear,p.fogFar,abgr(p.fogColor));}else sceGuDisable(GU_FOG);
    // Texture function. The game's combiner is a D3D8 texture stage; map the common cases.
    int tfx=GU_TFX_MODULATE,tcc=GU_TCC_RGBA;bool tex=textured;
    const auto uses=[](const Combiner& c,ArgumentSource s){return c.first.source==s||c.second.source==s;};
    if(textured){
        const bool colorTex=uses(p.color,ArgumentSource::Texture),alphaTex=uses(p.alpha,ArgumentSource::Texture);
        switch(p.color.operation){
        case ColorOperation::Disabled:case ColorOperation::First:case ColorOperation::Second:{
            const auto src=p.color.operation==ColorOperation::Second?p.color.second.source:p.color.first.source;
            if(src==ArgumentSource::Texture){tfx=GU_TFX_REPLACE;}else tex=false;break;}
        case ColorOperation::Add:tfx=GU_TFX_ADD;break;
        case ColorOperation::Multiply:break;
        default:log_once(skippedCombiners,"colour operation other than first/second/multiply/add (using modulate)");break;
        }
        if(tex&&colorTex&&!alphaTex)tcc=GU_TCC_RGB;
    }
    if(tex){sceGuEnable(GU_TEXTURE_2D);sceGuTexFunc(tfx,tcc);}else sceGuDisable(GU_TEXTURE_2D);
    sceGuTexFilter(p.minFilter==Filter::Nearest?GU_NEAREST:GU_LINEAR,p.magFilter==Filter::Nearest?GU_NEAREST:GU_LINEAR);
    sceGuTexWrap(p.addressU==Address::Clamp?GU_CLAMP:GU_REPEAT,p.addressV==Address::Clamp?GU_CLAMP:GU_REPEAT);
    // Viewport rectangle in PSP pixels, clipped by scissor.
    const auto& v=d.viewport;
    const int x0=int(offsetX+float(v.x)*scale),y0=int(float(v.y)*scale),x1=int(offsetX+float(v.x+v.width)*scale+.5f),y1=int(float(v.y+v.height)*scale+.5f);
    sceGuScissor(std::max(0,x0),std::max(0,y0),std::min(SCR_W,x1),std::min(SCR_H,y1));
    if(world){
        sceGuViewport(2048+(x0+x1)/2-SCR_W/2,2048+(y0+y1)/2-SCR_H/2,x1-x0,y1-y0);
        sceGumMatrixMode(GU_PROJECTION);{auto m=multiply(d.matrix[2],zFix);sceGumLoadMatrix(reinterpret_cast<const ScePspFMatrix4*>(m.data()));}
        sceGumMatrixMode(GU_VIEW);sceGumLoadMatrix(reinterpret_cast<const ScePspFMatrix4*>(d.matrix[1].data()));
    }
}

void Renderer::issue(const State& d,Topology primitive,u32 count,const void* data,u32 stride,const void* index,IndexType indexFormat,const void* instance,u32 instanceBytes){
    if(!count||!data)return;
    if(d.target!=SCREEN){log_once(skippedTargets,"render target other than the screen");return;}
    if(primitive<Topology::Triangles){log_once(skippedPrimitives,"point/line topology");return;}
    begin_frame();++stats.batches;
    const bool screen=d.layout.screen,hasUv=d.layout.uv!=VertexAttributes::absent,hasColor=d.layout.diffuse!=VertexAttributes::absent;
    Texture* tex=hasUv&&d.texture?upload(d.texture):nullptr;
    const bool textured=tex!=nullptr;
    apply_state(d,!screen,textured);
    if(textured){sceGuTexMode(TEX_PSM,0,0,0);sceGuTexImage(0,int(tex->width),int(tex->height),int(tex->width),tex->data);++stats.textureBinds;}

    // Build the triangle list in GE vertex layout.
    const u32 vertices=vertex_count(primitive,count);
    const u32 triangles=primitive==Topology::Triangles?count:count;  // strip/fan: count triangles; list: count triangles
    const u32 outVertices=triangles*3;
    const auto* src=static_cast<const u8*>(data);
    const auto vid=[&](u32 i)->u32{
        if(!index)return i;
        return indexFormat==IndexType::UInt16?static_cast<const uint16_t*>(index)[i]:static_cast<const uint32_t*>(index)[i];
    };
    (void)vertices;
    const bool useFactor=d.pipeline.color.first.source==ArgumentSource::Factor||d.pipeline.color.second.source==ArgumentSource::Factor||
                         d.pipeline.alpha.first.source==ArgumentSource::Factor||d.pipeline.alpha.second.source==ArgumentSource::Factor;
    const u32 instances=instance?instanceBytes/68:1;
    // GE through mode (screen vertices) takes UVs in texels, not 0..1.
    const float uScale=(screen&&tex)?float(tex->width):1.f,vScale=(screen&&tex)?float(tex->height):1.f;
    for(u32 inst=0;inst<instances;++inst){
        u32 factor=d.pipeline.textureFactor;
        if(instance){
            const auto* rec=static_cast<const u8*>(instance)+inst*68;
            std::memcpy(&factor,rec+64,4);
            sceGumMatrixMode(GU_MODEL);sceGumLoadMatrix(reinterpret_cast<const ScePspFMatrix4*>(rec));
        }else if(!screen){sceGumMatrixMode(GU_MODEL);sceGumLoadMatrix(reinterpret_cast<const ScePspFMatrix4*>(d.matrix[0].data()));}
        const u32 bytes=outVertices*sizeof(GuVertex);
        if(arenaUsed+bytes>ARENA_BYTES){log_once(skippedArena,"vertex arena full (frame dropped geometry)");return;}
        auto* out=reinterpret_cast<GuVertex*>(arena+arenaUsed);arenaUsed+=(bytes+63)&~63u;
        u32 o=0;
        for(u32 t=0;t<triangles;++t){
            u32 a,b,c;
            if(primitive==Topology::Triangles){a=t*3;b=a+1;c=a+2;}
            else if(primitive==Topology::Fan){a=0;b=t+1;c=t+2;}
            else {a=(t&1)?t+1:t;b=(t&1)?t:t+1;c=t+2;}
            const u32 ids[3]{vid(a),vid(b),vid(c)};
            for(u32 k=0;k<3;++k){
                const u8* v=src+size_t(ids[k])*stride;float pos[4];std::memcpy(pos,v,screen?16:12);
                GuVertex& g=out[o++];
                u32 color=0xffffffffu;
                if(useFactor)color=abgr(factor);else if(hasColor){std::memcpy(&color,v+d.layout.diffuse,4);color=abgr(color);}
                g.color=color;
                if(hasUv){std::memcpy(&g.u,v+d.layout.uv,8);g.u*=uScale;g.v*=vScale;}else{g.u=g.v=0;}
                if(screen){
                    g.x=offsetX+pos[0]*scale;g.y=pos[1]*scale;
                    g.z=std::fmin(1.f,std::fmax(0.f,pos[2]))*65535.f;
                }else{g.x=pos[0];g.y=pos[1];g.z=pos[2];}
            }
        }
        sceKernelDcacheWritebackRange(out,bytes);
        if(screen)sceGuDrawArray(GU_TRIANGLES,VTYPE|GU_TRANSFORM_2D,int(outVertices),nullptr,out);
        else{sceGumUpdateMatrix();sceGuDrawArray(GU_TRIANGLES,VTYPE|GU_TRANSFORM_3D,int(outVertices),nullptr,out);}
    }
}

void Renderer::draw(Topology primitive,u32 count,const void* data,u32 stride,const void* indices,IndexType indexFormat){
    ++stats.calls;state.stride=stride;
    // Instanced sprite batches are only produced by the upstream GL path; draw each primitive directly.
    issue(state,primitive,count,data,stride,indices,indexFormat,nullptr,0);
}
void Renderer::draw_batch(u32 count,const void* data,u32 stride){
    ++stats.calls;state.stride=stride;stats.directBytes+=count*3*stride;
    issue(state,Topology::Triangles,count,data,stride,nullptr,IndexType::UInt16,nullptr,0);
}
void Renderer::flush(){}   // draws are issued immediately; nothing is batched on the CPU
void Renderer::discard(){}

void Renderer::clear(u32 flags,u32 c,float depth,u32,const i32* rects,u32 count){
    if(state.target!=SCREEN){log_once(skippedClears,"clear of a render target other than the screen");return;}
    begin_frame();
    const auto& v=state.viewport;
    const bool full=!rects||(count==1&&rects[0]<=int(v.x)&&rects[1]<=int(v.y)&&rects[2]>=int(v.x+v.width)&&rects[3]>=int(v.y+v.height));
    if(full&&v.width>=640&&v.height>=480){
        sceGuScissor(0,0,SCR_W,SCR_H);
        sceGuClearColor(abgr(c));sceGuClearDepth(unsigned(std::fmin(1.f,std::fmax(0.f,depth))*65535.f));
        sceGuClear((flags&1?GU_COLOR_BUFFER_BIT:0)|(flags&2?GU_DEPTH_BUFFER_BIT:0));
        return;
    }
    // Partial / sub-viewport clears: fill with a flat quad per rectangle (colour only; depth reset is skipped).
    if(!(flags&1))return;
    sceGuDisable(GU_TEXTURE_2D);sceGuDisable(GU_BLEND);sceGuDisable(GU_ALPHA_TEST);sceGuDisable(GU_DEPTH_TEST);sceGuDisable(GU_FOG);
    sceGuScissor(0,0,SCR_W,SCR_H);
    const i32 whole[4]{i32(v.x),i32(v.y),i32(v.x+v.width),i32(v.y+v.height)};
    if(!rects){rects=whole;count=1;}
    for(u32 i=0;i<count;++i){
        const i32* r=rects+i*4;
        auto* q=reinterpret_cast<GuVertex*>(arena+arenaUsed);arenaUsed+=128;
        const float x0=offsetX+r[0]*scale,y0=r[1]*scale,x1=offsetX+r[2]*scale,y1=r[3]*scale;
        const GuVertex quad[6]{{0,0,abgr(c),x0,y0,0},{0,0,abgr(c),x1,y0,0},{0,0,abgr(c),x0,y1,0},{0,0,abgr(c),x1,y0,0},{0,0,abgr(c),x1,y1,0},{0,0,abgr(c),x0,y1,0}};
        std::memcpy(q,quad,sizeof(quad));sceKernelDcacheWritebackRange(q,sizeof(quad));
        sceGuDrawArray(GU_TRIANGLES,VTYPE|GU_TRANSFORM_2D,6,nullptr,q);
    }
}

void Renderer::copy(u32,const i32*,u32,const i32*){log_once(skippedCopies,"copy() between surfaces");}
bool Renderer::resample(u32,const i32*,u32,const i32*,const float*,u32,u32){log_once(skippedResamples,"resample()");return false;}
void Renderer::read(u32){}
void Renderer::release(u32 id){auto it=textures.find(id);if(it==textures.end())return;textureBytes-=it->second.bytes;std::free(it->second.data);textures.erase(it);}
void Renderer::present(u32 id){pending=id;++stats.frames;if(!defer)commit();}

bool Renderer::commit(){
    if(!pending)return false;
    pending=0;
    if(started){
        sceGuFinish();sceGuSync(0,0);
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
        started=false;
    }else sceDisplayWaitVblankStart();   // nothing drawn: still pace the loop to 60 Hz
    evict_textures();++frameIndex;
    ++stats.presentations;return true;
}
}

extern "C" {
const touhou::sdl::Statistics* sdl_stats(){static touhou::sdl::Statistics zero{};return touhou::sdl::current()?&touhou::sdl::current()->stats:&zero;}
void sdl_defer(int enabled){if(auto* r=touhou::sdl::current())r->defer=enabled;}
int sdl_commit(){return touhou::sdl::current()&&touhou::sdl::current()->commit();}
const char* sdl_error(){return touhou::sdl::current()?touhou::sdl::current()->error():SDL_GetError();}
int sdl_version(){return SDL_GetVersion();}
double sdl_ticks(){return double(SDL_GetTicksNS())/1000000.0;}
}
