// audio.h: sound. A miniaudio device (or a silent null device when there is none, or in headless runs) and our own
// mixer: voices on six buses (master, music, sfx, ambience, voice, ui; volumes kept in settings), 3D sources relative to
// the listener (distance attenuation with min/max distance and rolloff, equal-power panning, doppler, air absorption,
// muffling behind), a reverb send, procedural music (music.h) and live ambience beds (synth.h).
//   Clips: a file path (WAV/MP3/FLAC/OGG; relative paths look in data/, assets/, the user folder) or a synth sound
//   "synth:<name>" (data/audio/sfx*.json, babble "synth:babble:<text>"). Decoded and rendered sounds are cached; long
//   files stream (music bus, or PlayParams::stream).
//   Threads: the game thread calls this API; commands go to the audio callback through a lock-free queue and the
//   callback only mixes. Files decode and synth sounds render on the job system; streams refill on a streamer thread.
//   Positions are world doubles; the listener follows the active camera (the editor's, or player 1's in play), or an
//   AudioListener component.
// Components (reflection): AudioSource, AudioListener, AmbienceBed, MusicZone. Console: audio.* (audio.list). Editor
// panel: "Audio".
#pragma once
#include "scene.h"

namespace kosmos {

enum class AudioBus : u8 { Master, Music, Sfx, Ambience, Voice, Ui, Count };
const char* audioBusName(AudioBus b);
AudioBus audioBusOf(const std::string& name);   // "sfx" -> AudioBus::Sfx (unknown -> Sfx)

struct PlayParams {
  float volume = 1, pitch = 1;
  AudioBus bus = AudioBus::Sfx;
  bool loop = false;
  bool spatial = false;           // 3D: placed at pos (or at the entity)
  dvec3 pos{0};                   // world position (spatial), at the time of the call
  u32 entity = 0;                 // follow this entity's world position (spatial)
  u32 frame = 0;                  // a fixed pos stays put in this entity's frame (0: the planet whose sphere of
                                  // influence holds it, so a sound on a planet moves with it as it spins and orbits)
  float minDistance = 1.5f;       // full volume within
  float maxDistance = 80;         // silent beyond
  float rolloff = 1;              // inverse-distance rolloff (0 = no attenuation, larger = faster)
  float doppler = 1;              // 0 = off
  float reverb = 0.15f;           // send to the reverb (0..1)
  float fadeIn = 0;               // seconds
  float delay = 0;                // seconds before it starts
  bool stream = false;            // decode a file while it plays (long music); auto for the music bus and big files
  bool jitter = true;             // synth sounds: vary pitch and level a little each play (their own amounts)
};

namespace audio {
bool running();                   // the mixer is up (with a device or a null one)
std::string deviceName();         // "" = null/offline
int play(const std::string& clip, const PlayParams& p = {});   // a handle (> 0), 0 if nothing will play
int playAt(const std::string& clip, dvec3 worldPos, float volume = 1, AudioBus bus = AudioBus::Sfx);
int playUi(const std::string& clip, float volume = 1);
void stop(int handle, float fadeOut = 0.03f);
void stopAll(float fadeOut = 0.1f, bool includeMusic = false);
bool isPlaying(int handle);       // started or still waiting for its sound to be made
void setVolume(int handle, float v);
void setPitch(int handle, float p);
void setPosition(int handle, dvec3 worldPos);
// a held sound: call every frame while it should sound (a jetpack, a beam); it starts on the first call and fades out
// a moment after the last. Keyed by any string the caller picks; survives game-module hot reloads.
void hold(const std::string& key, const std::string& clip, const PlayParams& p = {});
void preload(const std::string& clip, bool loop = false);   // decode/render ahead (no sound); loop: the seamless loop
void setBusVolume(AudioBus b, float v);  // 0..1, saved in settings
float busVolume(AudioBus b);
void setBusMute(AudioBus b, bool mute);
// music: a mood or style (music_styles.json; "space", "surface:forest:night", "battle"...), or a file ("file:x.ogg" or
// any path with an audio extension); "" or "off" stops. Crossfades over `fade` seconds. seed 0 = random.
void music(const std::string& moodOrFile, u32 seed = 0, float fade = 3.5f);
std::string musicNow();           // the mood/file asked for ("" none)
void musicStinger(const std::string& name);   // "fanfare"
// ambience bed: a preset (synth.h bedPreset: ship, station, space, stormy, helmet...) at a level; "" or "off" clears.
// Mixed with any AmbienceBed components in the scene.
void bed(const std::string& preset, float level = 1);
// the listener: by default it follows the active camera; override for one frame (call every frame) with this
void setListener(dvec3 pos, dquat rot);
void listener(dvec3& pos, dquat& rot);   // where it is now
// offline rendering (tests, tools): a clip rendered/decoded to mono 48 kHz, and written as a 16-bit WAV
std::vector<float> renderClip(const std::string& clip, int take = 0, u32 seed = 1);
bool writeWav(const std::string& path, const std::vector<float>& samples, int channels = 1, int rate = 48000);
bool capture(const std::string& wavPath, double seconds);   // record the master mix (stereo) to a WAV
json status(bool voices = false);   // device, buses (volume, mute, peak), music, bed, cache, cpu; voices: the live list

// engine side (audio_scene.cpp drives these from one update hook)
bool start();                       // the device (or null/offline) and the mixer
void update(double dt);             // listener, 3D, holds, loads, music, beds
void shutdown();
void bedAdd(const std::string& preset, float weight);   // this frame's bed contributions (AmbienceBed components)
bool previewInEditor();             // play scene audio while editing (editor panel toggle)
void setPreviewInEditor(bool on);
}  // namespace audio

// ---- components ---------------------------------------------------------------------------------------------------
// A sound on an entity: plays in play mode (autoplay), or while previewing in the editor; follows the entity in 3D.
struct AudioSource : Component {
  static constexpr const char* TYPE = "AudioSource";
  const char* typeName() const override { return TYPE; }
  std::string clip = "synth:ship_computer_chatter";   // a file (data/..., assets/...) or synth:<name>
  float volume = 1, pitch = 1;
  bool loop = true, spatial = true, autoplay = true, stream = false;
  float minDistance = 2, maxDistance = 60, rolloff = 1, doppler = 1, reverb = 0.15f;
  u8 bus = (u8)AudioBus::Sfx;
  int handle = 0;          // runtime
  bool played = false, previewing = false;
  void play();             // start it now (game code, the editor's preview)
  void stop(float fade = 0.1f);
  bool isPlaying() const;
  PlayParams params() const;
  void onAdd(Scene&) override;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void update(Scene&, double dt) override;
};
// Where the scene is heard from in play mode (else player 1's camera).
struct AudioListener : Component {
  static constexpr const char* TYPE = "AudioListener";
  const char* typeName() const override { return TYPE; }
  bool active = true;
  void update(Scene&, double dt) override;
};
// A live ambience bed (synth.h presets: ship, station, space, stormy, volcanic, helmet...), everywhere (radius 0) or
// around the entity, fading out over `falloff` metres past the radius.
struct AmbienceBed : Component {
  static constexpr const char* TYPE = "AmbienceBed";
  const char* typeName() const override { return TYPE; }
  u8 preset = 0;
  float volume = 1, radius = 0, falloff = 15;
  void update(Scene&, double dt) override;
};
// The music while the listener is inside (radius 0: everywhere); the highest priority zone wins; crossfades.
struct MusicZone : Component {
  static constexpr const char* TYPE = "MusicZone";
  const char* typeName() const override { return TYPE; }
  std::string mood = "space";   // a mood or style (music_styles.json), or a music file
  float radius = 0, fade = 3.5f;
  int priority = 0;
  u64 seed = 0;                 // 0: a new piece each time
  void update(Scene&, double dt) override;
};

void registerAudioComponents();   // Engine::init: components, commands, the editor panel, the device

}  // namespace kosmos
