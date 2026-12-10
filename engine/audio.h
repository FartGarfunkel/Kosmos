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
// Components (reflection): AudioSource, AudioListener, AmbienceBed, MusicZone, ReverbZone, AdaptiveMusic. Console:
// audio.* (audio.list). Editor panel: "Audio".
// Audio v2:
//   * acoustics: the listener's surroundings are probed with rays (open sky, a cave, a room) and set the reverb (early
//     reflections from the real wall distances + Godot's Freeverb); ReverbZone boxes/spheres override it with presets;
//     underwater the world is heard low-passed. Sounds behind terrain, grids or bodies are low-passed and quieter
//     (rays on a budget; sound that finds an opening near the line is muffled less).
//   * effects: Godot's (reverb, EQ, filters, compressor, limiter, delay, chorus, phaser, distortion, pitch shift) as
//     chains per bus (busFx*, the Audio panel, data/audio/buses.json) and per voice (PlayParams::fx).
//   * music: changes on the next beat or bar, intensity layers (stems) for combat, stingers in the piece's key;
//     AdaptiveMusic drives it from the game (hostiles near the player, health, biome, time of day, weather).
//   * game sound: footsteps/landings/impacts/skids by surface (no repeats), live engine/tyre/wind/rain/thruster
//     synthesis, ambience by biome, time of day and weather, thunder after lightning, creature calls, babble and
//     dialogue with captions that duck the music.
#pragma once
#include "scene.h"

namespace kosmos {

enum class AudioBus : u8 { Master, Music, Sfx, Ambience, Voice, Ui, Count };
const char* audioBusName(AudioBus b);
AudioBus audioBusOf(const std::string& name);   // "sfx" -> AudioBus::Sfx (unknown -> Sfx)

// when a change of music happens (Godot interactive_music's transition points)
enum class MusicSync : u8 { Now, Beat, Bar, End };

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
  bool occlude = true;            // spatial: muffled behind walls (rays from the listener)
  int take = -1;                  // synth sounds: this take (-1: a random one, never the last one played)
  std::string fx;                 // the voice's own effects: "lowpass cutoff=800 | distortion drive=0.4" (audio.fx types)
  // (parity1) variations: each play scales pitch and volume by 1 +- these (0.1 = up to 10% either way)
  float pitchRandom = 0, volumeRandom = 0;
};

// a live engine (audio::engine): the firing pulses of `cylinders` at rpm through exhaust and intake resonances
struct EngineSound {
  float rpm = 900, load = 0;      // load 0..1: how hard it works (throttle against resistance)
  float throttle = 0;             // 0..1 (off-throttle at high rpm: burble and pops)
  int cylinders = 4;
  float size = 1;                 // 0.5 a bike, 1 a car, 2 a truck: deeper and slower resonances
  int kind = 0;                   // 0 petrol, 1 diesel, 2 electric (a whine), 3 turbine (a jet / ship drive)
};
// tyres rolling and sliding on a surface (sound tag: stone, gravel, grass, sand, snow, mud, metal, wood...)
struct TyreSound {
  float speed = 0;                // m/s
  float slip = 0;                 // 0..1 how hard they slide (skid)
  float load = 1;                 // 0..2 weight on them
  std::string surface = "stone";
};
// a voice for babble and creature calls
struct VoiceProfile {
  float pitch = 220;              // Hz
  float formant = 1;              // vocal tract scale (small creatures > 1, big < 1)
  float rough = 0;                // 0..1 growl
  float breath = 0.2f;            // 0..1 air in it
  bool triangle = false;          // a softer source
  int seed = 0;
};
// what the listener hears round them (audio_env.cpp)
struct AudioEnvironment {
  float enclosure = 0;            // 0 open sky .. 1 closed in
  float sky = 1;                  // how much of the sky is open above
  float meanDistance = 0;         // metres to what the rays hit
  float ceiling = -1;             // metres to what is overhead (-1: open sky)
  bool ceilingRock = false;       // ... and it is the terrain (a cave), not a roof
  float wet = 0, roomSize = 0, damp = 0, predelayMs = 0;
  bool underwater = false;
  std::string zone;               // the ReverbZone preset in force ("" none: estimated)
  std::string estimate;           // "outdoors", "forest", "cave", "room", "hall"...
};

namespace audio {
bool running();                   // the mixer is up (with a device or a null one)
std::string deviceName();         // "" = null/offline
// clip: a file (data/..., assets/...), synth:<name>, or (parity1) several to pick from at random, never the same one
// twice in a row: "step1.wav|step2.wav|step3.wav", or a sound list file "*.sounds.json":
//   {"clips": ["a.wav", "b.ogg", "synth:thud"], "pitch": [0.9, 1.1], "volume": [0.8, 1.0]}
int play(const std::string& clip, const PlayParams& p = {});   // a handle (> 0), 0 if nothing will play
std::string pickVariation(const std::string& clip, PlayParams& p);   // (parity1) the one clip a list plays now (p varied)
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
// sync: start it (and let the old one go) now, on the next beat, on the next bar, or when the piece ends.
void music(const std::string& moodOrFile, u32 seed = 0, float fade = 3.5f, MusicSync sync = MusicSync::Now);
std::string musicNow();           // the mood/file asked for ("" none)
// stingers: fanfare, victory, defeat, danger, discovery, combat (in the key of the piece playing, on the beat), or a
// file ("file:x.ogg") on the music bus
void musicStinger(const std::string& name, MusicSync sync = MusicSync::Beat);
// intensity 0 calm .. 1 full combat: the procedural music's layers (rhythm, then the combat layer) and file stems fade in
void musicIntensity(float x);
float musicIntensity();
// stems of one piece as files, started in sync and faded by intensity (stem i is heard above from[i])
void musicStems(const std::vector<std::string>& files, const std::vector<float>& from, float bpm = 0, float fade = 2);
json musicInfo();                 // bpm, beat, bar, position, next bar, layers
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

// ---- effects (Godot's audio effects, ported): chains per bus ----------------------------------------------------------
// types: reverb eq6 eq10 lowpass highpass bandpass notch lowshelf highshelf peak compressor limiter delay chorus phaser
// distortion pitchshift gain (fxTypes() lists their parameters). Saved with busFxSave to data/audio/buses.json.
int busFxAdd(AudioBus b, const std::string& type, const json& params = json::object());   // the slot, -1 if not
bool busFxSet(AudioBus b, int slot, const std::string& param, float v);
bool busFxBypass(AudioBus b, int slot, bool bypass);
void busFxRemove(AudioBus b, int slot);
void busFxClear(AudioBus b);
json busFx(AudioBus b);             // [{type, bypass, params: {name: value}}]
json fxTypes();
bool busFxLoad(const json& j);      // {"sfx": [{type, params}...], ...}
json busFxSave();
bool busFxSaveFile();               // the project's data/audio/buses.json

// ---- environment -------------------------------------------------------------------------------------------------------
AudioEnvironment environment();
// force the acoustics (a ReverbZone preset name: outdoors forest cave hall room vehicle underwater...) for `seconds`
// (0: until cleared with ""); a cutscene, a helmet, a test
void environmentOverride(const std::string& preset, float seconds = 0);

// ---- live synthesised sounds: call every frame while they should sound (like hold) ------------------------------------
void engineSound(const std::string& key, const EngineSound& e, const PlayParams& p = {});
void tyreSound(const std::string& key, const TyreSound& t, const PlayParams& p = {});
void thrusterSound(const std::string& key, float power, float size = 1, const PlayParams& p = {});   // rocket / jet roar
void windSound(const std::string& key, float speed, const PlayParams& p = {});                        // air rushing past (m/s)
void rainSound(const std::string& key, float intensity, float roof, const PlayParams& p = {});        // roof 0..1: on a roof above

// ---- voices -------------------------------------------------------------------------------------------------------------
// babble a line at an entity (or 2D if 0) with a caption; the music ducks under the voice bus while it speaks
int say(const std::string& text, u32 entity = 0, const std::string& speaker = "", const VoiceProfile& v = {}, float volume = 0.8f);
// a dialogue line: a voice file (a path or "file:...") or, if there is no such file, babble of the caption; captioned
int line(const std::string& clip, const std::string& caption, const std::string& speaker = "", u32 entity = 0, float volume = 1);
// a creature's call at an entity: kind idle|call|angry|hurt|death; species: a synth voice (vx.wolf -> "wolf") if there
// is one, else made from the profile (size scales pitch and formants)
int creature(u32 entity, const std::string& species, const std::string& kind = "idle", float size = 1, const VoiceProfile* v = nullptr);
VoiceProfile voiceFor(u32 entity);  // a stable voice per entity (seeded by its id)

// ---- game-driven sound --------------------------------------------------------------------------------------------------
// a feel event's sound (physics_components feelEvent): kind step|jump|land|impact|skid|splash on a surface (surface()
// index; -2 a ladder): a recipe per surface and kind, louder and brighter with speed, never the same take twice running
void feelSound(const std::string& kind, dvec3 pos, float speed, int surface, bool quiet, u32 entity);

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
  float pitchRandom = 0, volumeRandom = 0;   // (parity1) each play: 1 +- these (clip may list "a.wav|b.wav" or a .sounds.json)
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
  u8 sync = 2;                  // MusicSync: when the change happens (now, beat, bar, end of the piece)
  void update(Scene&, double dt) override;
};
// Acoustics inside a box (half extents `size`) or sphere (radius size.x): a preset, blended in over `blend` metres
// outside it; the highest priority wins where zones overlap. Outside all zones the listener's surroundings are
// estimated from rays.
struct ReverbZone : Component {
  static constexpr const char* TYPE = "ReverbZone";
  const char* typeName() const override { return TYPE; }
  u8 preset = 0;                // outdoors forest cave hall room vehicle underwater (+ custom: the fields below)
  u8 shape = 0;                 // 0 box, 1 sphere
  vec3 size{5, 3, 5};
  float blend = 2;
  int priority = 0;
  float wet = -1, roomSize = -1, damp = -1;   // >= 0: override the preset's
  bool underwater = false;      // the world low-passed inside it
  void update(Scene&, double dt) override;
  void draw(const Scene&, const WorldXf&, FrameScene&) const override;
};
// Music from the game: exploration music by the place (auto: planet kind, biome, cave, night, weather), combat music
// when hostiles near the player have it as a target, intensity layers by how many and by the player's health.
struct AdaptiveMusic : Component {
  static constexpr const char* TYPE = "AdaptiveMusic";
  const char* typeName() const override { return TYPE; }
  std::string explore = "auto"; // a mood or style, or "auto"
  std::string combat = "battle";
  float combatRadius = 35;      // hostiles this near the player count
  float calmDelay = 6;          // seconds without hostiles before the music calms down
  u8 sync = 2;                  // MusicSync for changes (bar)
  bool stingers = true;         // a stinger when a fight starts / is won
  float intensity = 0;          // read-only: what it drives
  std::string state;            // read-only: explore / combat / danger
  void update(Scene&, double dt) override;
  void onRemove(Scene&) override;
};

void registerAudioComponents();   // Engine::init: components, commands, the editor panel, the device

}  // namespace kosmos
