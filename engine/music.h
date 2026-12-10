// music.h: procedural music, ported from DokuQuest (the owner's own composer). Nothing is recorded: a composer writes a
// piece for a style (modes, roots, tempo, progressions, instruments, layers that enter and leave) from a seed, and a band
// of synthesised instruments (piano, pads, harp, flute, strings, choir, brass, mallets, plucks, drums... 41 of them) plays
// it live on the audio thread through a tone filter, a hall and a gentle compressor.
//   Interactive (after Godot's interactive_music): a change can wait for the next beat, bar or the piece's end; the
//   old piece is cut there (notes past it dropped, its deck faded) and the new one starts on that downbeat. Every piece
//   is written with intensity layers (0 the piece, 1 its ornaments, 2 a drive of drums and a pulsing bass, 3 a combat
//   layer of string ostinato, brass and timpani) that fade in and out with setIntensity. Stingers play in the key of the
//   piece, on the beat.
//   Moods: data/audio/music_styles.json "moods" maps a mood ("space", "surface:forest:night", "world:frozen:cave",
//   "battle"...) to weighted styles; a style name plays directly. The director (game thread) composes, schedules notes a
//   little ahead on the audio clock, crossfades between two decks when the mood changes, and keeps a mood going piece
//   after piece (a new seed each), with a short breath between pieces.
#pragma once
#include "synth.h"

namespace kosmos::snd {

enum MusicIns : u8 { MI_PIANO, MI_PAD, MI_BELL, MI_DRONE, MI_HARP, MI_FLUTE, MI_STRINGS, MI_CHOIR, MI_HORN, MI_BRASS, MI_MARIMBA,
  MI_KALIMBA, MI_MUSICBOX, MI_CELESTA, MI_PLUCK, MI_CLARINET, MI_CELLO, MI_TAIKO, MI_TIMPANI, MI_SNARE, MI_HAND, MI_FRAME,
  MI_SHAKER, MI_CYMBAL, MI_DULCIMER, MI_BASS, MI_UBASS, MI_GUITAR, MI_BOMBARD, MI_TREMOLO, MI_MANDOLIN, MI_DULCBOW, MI_BANDORA,
  MI_SAWFIDDLE, MI_FIDDLE, MI_STRUMBO, MI_ZEPPELIN, MI_KAZOO, MI_GURDY, MI_DRONELOW, MI_MEZZO, MI_COUNT };
int musicInsOf(const std::string& name);
const char* musicInsName(int ins);

// the music bus's decks: 0 and 3 crossfade between pieces, 2 stingers (a fanfare)
constexpr int NDECK = 4;

// game thread -> audio thread (carried by the mixer's command queue)
struct MusicCmd {
  enum T : u8 { Note, Deck, Hall, Clear, ClearAfter, Layer } t = Note;
  u8 ins = 0, deck = 0, layer = 0;
  double at = 0;            // Note: start time on the audio clock (s); Deck: when (0 now); ClearAfter: from when
  float a = 0, b = 0, c = 0;   // Note: midi, dur, vel | Deck, Layer: target gain, ramp s | Hall: wet, width
};

class MusicSynth {   // audio thread
 public:
  MusicSynth();
  ~MusicSynth();
  void command(const MusicCmd& c);
  void render(float* stereo, int n, double t0);   // adds the music into stereo (the bus fader is applied after)
  int voices() const;
  struct Impl;
  std::unique_ptr<Impl> m;
};

struct MusicNote { double t; u8 ins, deck = 0; float m, d, v; u8 layer = 0; };
constexpr int NLAYER = 4;   // 0 the piece, 1 ornaments, 2 drive, 3 combat
// style or "style:night"; beat (s) and root (midi) of the piece written
std::vector<MusicNote> composeMusic(const std::string& style, u32 seed, double* beat = nullptr, int* root = nullptr);
std::vector<MusicNote> composeBattle(const std::string& style, u32 seed, int bars);
std::vector<MusicNote> composeFanfare(int root);
// stingers: fanfare victory defeat danger discovery combat (empty if unknown), times in seconds from 0
std::vector<MusicNote> composeStinger(const std::string& name, int root, double beat);
const std::vector<std::string>& stingerNames();
bool musicStyleExists(const std::string& style);
bool musicStyleHall(const std::string& style, float& wet, float& width);
std::vector<std::string> musicStyleNames();
std::vector<std::string> musicMoodNames();
// a mood -> one of its styles (r in 0..1 picks by weight); a style name is itself; "" if neither
std::string musicPickStyle(const std::string& mood, float r);
void musicReloadTables();
i64 musicTablesMTime();

class MusicDirector {   // game thread
 public:
  using Send = std::function<void(const MusicCmd&)>;
  MusicDirector(Send send, std::function<double()> clock);
  ~MusicDirector();
  // "" stops. sync: 0 now, 1 the next beat, 2 the next bar, 3 when the piece playing ends
  void play(const std::string& mood, u32 seed = 0, float fade = 3.5f, int sync = 0);
  void stop(float fade = 2.5f, double at = 0);   // at: from this time on the clock (0 now)
  void stinger(const std::string& name, int sync = 1);
  void setIntensity(float x);   // 0..1: the layers' gains
  // the next beat (kind 1), bar (2) or the end of the piece (3) at or after `after` on the clock; 0 if nothing plays
  double nextBoundary(int kind, double after) const;
  json info() const;            // bpm, beat, bar, position, next bar, layers
  void update(double dt);
  std::string mood() const;     // what was asked for
  std::string style() const;    // the style of the piece playing
  u32 seed() const;
  bool playing() const;
  double pieceTime() const;     // seconds into the piece
  double pieceLength() const;
  float gapMin = 2, gapMax = 6;   // the breath between two pieces of a mood
  struct Impl;
  std::unique_ptr<Impl> m;
};

}  // namespace kosmos::snd
