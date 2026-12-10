// video.h: (polishA) video playback. MPEG-1 video + MP2 audio in an MPEG program stream (.mpg), decoded by pl_mpeg
// (third_party/pl_mpeg, MIT): small, one file, no codec licensing to worry about. Make one with
//   ffmpeg -i in.mp4 -c:v mpeg1video -q:v 4 -c:a mp2 -b:a 192k -ar 48000 -f mpeg out.mpg
//   Pictures: each video owns a GL texture (RGBA8) updated as frames come due, plus an sRGB view of it for materials.
//   Sound: a voice in the engine mixer (audio.h; any bus, 3D on an entity if asked), mono. The audio decides the
//   clock: frames are shown when the sample that goes with them is being played, so they stay in sync even when a
//   frame takes long or the mixer runs late. Without sound (no track, no device), the wall clock runs it.
//   Where it shows:
//     - VideoPlayer component: on the entity's MeshRenderer (one material or all of them), an in-world screen; the
//       sound comes from the entity. Plays in play mode (or in the editor with previewInEditor).
//     - RmlUi: <video src="movies/intro.mpg" autoplay loop volume="0.8" bus="voice" onended="close"/> (intro movies,
//       cutscenes); the element sends "ended" when a video that does not loop finishes.
//     - code: video::open(...) and video::texture(id) (an <img src="?video:<id>"/> shows one in a document too).
//   Console: video.open / video.play / video.pause / video.stop / video.seek / video.close / video.info / video.list.
#pragma once
#include "audio.h"
#include "scene.h"

namespace kosmos {

struct VideoOptions {
  bool loop = false;
  bool autoplay = true;           // start playing at once (else: paused on its first frame)
  float volume = 1;
  AudioBus bus = AudioBus::Sfx;
  u32 entity = 0;                 // 3D sound at this entity (0: not spatial)
  float minDistance = 2, maxDistance = 40;
};

namespace video {
int open(const std::string& path, const VideoOptions& o = {});   // a video id (> 0), 0 if it cannot be read (logged)
void close(int id);
void play(int id);
void pause(int id);
void stop(int id);                     // pause and go back to the start
void seek(int id, double seconds);
void setVolume(int id, float v);
void setLoop(int id, bool loop);
bool playing(int id);
bool ended(int id);                    // a video that does not loop has shown its last frame (and played its sound)
double time(int id);                   // seconds into the video
double duration(int id);
ivec2 size(int id);
u32 texture(int id, bool srgb = false);   // its GL texture (0 before the first frame); srgb: the view for materials
std::string resolve(const std::string& path, const std::string& relativeTo = "");   // the file ("" if none)
json info(int id);
// the UI renderer (ui_render.cpp): textures "?video:<id>" come from here and are not the renderer's to delete
bool uiTexture(const std::string& source, u32& tex, ivec2& size);
bool uiOwns(u32 tex);
}  // namespace video

// A video on this entity: shown on its MeshRenderer's material(s), heard from the entity.
struct VideoPlayer : Component {
  static constexpr const char* TYPE = "VideoPlayer";
  const char* typeName() const override { return TYPE; }
  std::string video;               // an .mpg (MPEG-1 + MP2)
  bool autoplay = true;            // start in play mode
  bool loop = true;
  bool previewInEditor = false;    // play in the editor too (else: its first frame)
  float volume = 1;
  bool spatial = true;             // sound at the entity (else everywhere at the same level)
  float minDistance = 2, maxDistance = 40;
  u8 bus = (u8)AudioBus::Sfx;
  int material = -1;               // the MeshRenderer material that shows it (-1: every material)
  float glow = 1;                  // how much it lights itself (an emissive screen; 0: lit by the scene only)
  int id = 0;                      // runtime: the video
  std::string opened;              // runtime: the path it was opened from
  bool wasOn = false;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;
};

void registerVideo();          // Engine init (registerGraphicsComponents): the component, commands, the per-frame update
void registerVideoElement();   // ui.cpp: the <video> RmlUi element

}  // namespace kosmos
