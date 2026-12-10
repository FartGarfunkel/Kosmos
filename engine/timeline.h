// timeline.h: keyframes on any reflected property, and cutscene timelines (like Unity Timeline / Godot AnimationPlayer).
// A timeline is an asset (JSON, conventionally projects/<p>/timelines/<name>.timeline.json) with tracks:
//  - property: keys on any entity's reflected component field ("Light.intensity", "Camera.fov", "Script.props.x" is not
//    a field) or its transform ("Transform.pos", ".rot" in degrees, ".scale"). Numbers and vectors interpolate per key:
//    constant, linear or bezier (Hermite: in/out slopes per component; none = smooth automatic tangents); text, bools
//    and enums step.
//  - anim: a key plays an Animator graph state (or a clip without a graph) on the bound entity, with a cross-fade.
//  - audio: a key plays a sound at the bound entity (or flat, with no target), or switches the music.
//  - event: a key sends an event: Luau listeners get events.on("timeline", function(director, name, data, time)),
//    C++ timelineOnEvent(); "call" runs a method of the bound entity's script; markers fire as events too.
//  - camera: a key cuts to the bound Camera (scene_camera.cpp): it becomes active, the track's other cameras inactive.
//  - active: keys turn the bound entity on or off.
// Tracks name a slot ("hero", "cam1"). A Director component plays a timeline and binds slots to entities by GUID, id or
// name ("hero=#1234, cam1=Camera 2"); a slot nobody bound is the entity of that name ("self" = the Director's). So one
// timeline is reused with different actors. Play on start, loop, speed, skippable (the "skip_cutscene" action: the
// end state is applied, sounds stop, the "skipped" event fires). The Director runs where its entity is simulated (the
// server in a network game): the properties it moves replicate like any change.
// Editor: the Timeline panel (timeline_editor.cpp): tracks, a ruler to scrub and play, keys to add, move and delete,
// record (fields changed in the inspector become keys), a curve editor with tangent handles.
// Commands: timeline.new <path> [length], timeline.play/stop/skip/seek/info <director>, timeline.key ..., timeline.save.
// Luau: timeline.play(e[, from]) .stop(e) .skip(e) .seek(e, t) .time(e) .playing(e).
#pragma once
#include "app.h"

namespace kosmos {

enum class TlTrackType : u8 { Property, Anim, Audio, Event, Camera, Active, Count };
enum class TlInterp : u8 { Constant, Linear, Bezier };
const char* tlTrackTypeName(TlTrackType t);
const char* tlInterpName(TlInterp i);

struct TlKey {
  double t = 0;                 // seconds
  json v;                       // property: number, numeric array, bool or text; anim: state/clip; audio: sound; event: name;
                                // camera: the slot cut to; active: bool
  TlInterp interp = TlInterp::Bezier;   // how the segment starting here moves (property tracks)
  std::vector<double> in, out;  // bezier slopes per component (units per second); empty = automatic
  json data = json::object();   // anim {fade, layer}; audio {volume, music}; event {call, args, always}
};
struct TlTrack {
  TlTrackType type = TlTrackType::Property;
  std::string target;           // the slot ("" for audio: flat sound; events: the Director)
  std::string component, field; // property tracks: "Light" "intensity"; "Transform" "pos" | "rot" | "scale"
  std::vector<TlKey> keys;      // sorted by time
  bool muted = false;
  std::string label() const;    // "cam1 Transform.pos", "hero anim"...
  void sort();
};
struct TlMarker {
  double t = 0;
  std::string name;
};
struct TimelineDef {
  std::string path;
  double length = 10;           // seconds
  std::vector<TlTrack> tracks;
  std::vector<TlMarker> markers;
  u64 version = 1;              // bumps on every load or edit
  i64 mtime = 0;
};
using TimelineRef = std::shared_ptr<TimelineDef>;
TimelineRef timelineAsset(const std::string& path);   // cached, hot-reloaded; null if unreadable
bool timelineFromJson(const json& j, TimelineDef& out, std::string& err);
json timelineToJson(const TimelineDef& t);
bool timelineSave(TimelineDef& t);
void timelineEdited(TimelineDef& t);                  // changed in memory: directors pick it up
// a property track's value at a time (numbers per component; false if it has no keys or is not numeric)
bool tlEvalNumbers(const TlTrack& tr, double t, std::vector<double>& out);
json tlEval(const TlTrack& tr, double t);              // any value (steps for non-numeric)
void tlAutoSlopes(const TlTrack& tr, size_t k, std::vector<double>& in, std::vector<double>& out);   // the slopes used at key k

// a field as a timeline sees it (entity transform included): read and write as JSON
bool tlGetField(Entity& e, const std::string& comp, const std::string& field, json& out);
bool tlSetField(Entity& e, const std::string& comp, const std::string& field, const json& v);

struct DirectorRt;
struct Director : Component {
  static constexpr const char* TYPE = "Director";
  const char* typeName() const override { return TYPE; }
  std::string timeline;         // the .timeline.json it plays
  bool playOnStart = true;      // starts when play mode starts (or when it is made while playing)
  bool loop = false;
  float speed = 1;
  std::string bindings;         // "slot=#guid, slot2=name, slot3=42": who plays each part (unbound: the entity named so)
  bool skippable = true;
  std::string skipAction = "skip_cutscene";   // an input action (data/input.json)
  bool holdLast = true;         // at the end the last values stay (off: it goes back to how things were)
  std::shared_ptr<DirectorRt> rt;
  ~Director() override;
  void update(Scene&, double dt) override;
  void onRemove(Scene&) override;
};
u32 timelineSlotEntity(Scene& sc, const Director& d, const std::string& slot);   // 0 if none

// ---- API (director entity ids) -----------------------------------------------------------------------------------------
bool timelinePlay(u32 director, double from = 0);
bool timelineStop(u32 director);
bool timelinePause(u32 director, bool paused);
bool timelineSkip(u32 director);                     // to the end now (end state, sounds stop, "skipped")
bool timelineSeek(u32 director, double t);           // put everything where it is at t (scrubbing; nothing fires)
double timelineTime(u32 director);
bool timelinePlaying(u32 director);
// editor previews: remember every bound property first, restore it at the end
bool timelinePreviewBegin(u32 director);
void timelinePreviewEnd(u32 director);
bool timelinePreviewing(u32 director);
struct TimelineEvent {
  u32 director = 0, target = 0;
  std::string name;
  json data;
  double time = 0;
};
void timelineOnEvent(std::function<void(const TimelineEvent&)> fn);   // lives as long as the registering module

void registerTimeline();         // Engine::init (via registerAnimation): component, commands, Luau library, panel
void registerTimelineEditor();   // timeline_editor.cpp

}  // namespace kosmos
