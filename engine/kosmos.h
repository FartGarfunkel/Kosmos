// kosmos.h: the one header game code includes. Everything the engine offers to the game module.
#pragma once
#include "anim.h"
#include "app.h"
#include "audio.h"
#include "core.h"
#include "environment.h"
#include "flight.h"
#include "graphics.h"
#include "nav.h"
#include "physics.h"
#include "physics_components.h"
#include "planet.h"
#include "platform.h"
#include "render.h"
#include "savegame.h"
#include "scene.h"
#include "script.h"
#include "space.h"
#include "store.h"   // (parity2) achievements, stats, leaderboards, cloud saves, presence, lobbies
#include "ui.h"
#include "voxel.h"

#include <imgui.h>

#if defined(_WIN32)
#define KOSMOS_GAME_EXPORT extern "C" __declspec(dllexport)
#else
#define KOSMOS_GAME_EXPORT extern "C" __attribute__((visibility("default")))
#endif
