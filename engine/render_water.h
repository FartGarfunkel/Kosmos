// render_water.h: the water pass's hooks inside the renderer (render_water.cpp; water.h is the public side). Not for use
// outside the renderer.
//   waterPrepare  after skyPrepare: the FFT cascades (once per scene time), the near-field sea of this view, WaterParams
//   waterDraw     after the opaque scene (and GTAO): copies colour + depth, draws the sea mesh, WaterVolume tops,
//                 rivers and heightfields into the view (colour, depth, motion)
//   waterBindPost before post.glsl: WaterParams and the wave textures (the analytic sea further out, underwater fog)
// Bindings: uniform block 8, texture units 24-29.
#pragma once
#include "render_impl.h"

namespace kosmos {

void waterPrepare(Renderer::Impl& I, FrameCtx& f, RenderStats& st);
void waterDraw(Renderer::Impl& I, FrameCtx& f, RenderStats& st);
void waterBindPost();
bool waterParamsBound();              // the WaterParams block (8) is bound for effects drawn after post (particles)
const PlanetDraw* waterSeaPlanet();   // the planet / flat world whose sea has the waves in this view (post.glsl uWaterPlanet)
void waterShutdown(Renderer::Impl& I);

}  // namespace kosmos
