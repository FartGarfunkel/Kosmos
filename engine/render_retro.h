// render_retro.h: (polishA) retro looks (render_retro.cpp): the PS1 look and flat / toon shading for low-poly kits.
#pragma once
#include "render_impl.h"

namespace kosmos {
struct Shader;
void retroInit(Renderer::Impl& I);                       // lightingInit (render_look.cpp)
void retroShutdown(Renderer::Impl& I);
void retroUniforms(Shader& P, const FrameCtx& f);         // every model program (render_pbr.cpp)
Shader* retroModelProgram(Renderer::Impl& I, const FrameCtx& f);   // pbr.glsl's RETRO variant when its affine warp is on, else &I.pbr
void retroPost(Renderer::Impl& I, FrameCtx& f, ViewTarget& out);   // after the tonemap / upscale, before 2D (render.cpp)
void registerRetro();
int retroScale(const Camera& cam, ivec2 full);            // (polishB) the low-resolution look's whole scale for this view (1: none)
void retroForce(int height);                              // >= 0: the PS1 look on every view at that many lines; -1 off                                     // the RetroLook component, render.retro
}  // namespace kosmos
