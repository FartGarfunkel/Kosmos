/* miniaudio_impl.c: the one translation unit holding the miniaudio implementation (Kosmos engine/audio.cpp uses the
   API from miniaudio.h). stb_vorbis is compiled in front of it so miniaudio's decoder reads Ogg Vorbis too (see the
   "Vorbis" section of miniaudio.h). The engine mixes by itself, so miniaudio's high-level engine is left out. */
#define STB_VORBIS_HEADER_ONLY
#include "../stb/stb_vorbis.c"

#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_GENERATION
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#undef STB_VORBIS_HEADER_ONLY
#include "../stb/stb_vorbis.c"
