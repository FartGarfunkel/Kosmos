# Animation and timelines

## Animated models
Models in glTF (`.gltf`, `.glb`) can carry skeletons and animation clips (walk, run, jump...). Drop one into your
project (drag the file onto the editor) and place it. An **Animator** component plays its clips:
- *clip*: which one, *loop*, *speed*, *playing*.
- `anim.clips <entity>` lists a model's clips; `anim.play <entity> Walk` plays one.

## Animation graphs: walking, running and jumping by themselves
A character that walks, runs, jumps and idles needs to pick the right clip all the time. An **animation graph** does
that, with no code:
1. Select the character and type `anim.newgraph <entity>` in the Console (or use the **Animation** panel). It writes
   a starting graph from the model's clips (with a walk/run blend driven by speed if it has idle, walk and run clips)
   into `anim/<name>.animgraph.json` and puts it on the Animator's *graph*.
2. Open **View > Simulation > Animation**. You see the graph's **states** (idle, locomotion, jump...) and the **transitions**
   between them, with conditions ("speed > 0.1", "grounded is false").
3. **Parameters** like *speed* and *grounded* fill themselves from how the entity moves, so the Character behaviour,
   a NavAgent or physics animate it without code. Scripts can set others: `anim.set <entity> attack true`, or
   `anim.trigger <entity> jump`.

Graphs can also have **blend spaces** (smoothly mix walk and run by speed, or eight directions), **layers** (wave
with the arms while the legs run), **events** (a footstep at a frame of the clip, sent to the entity's script), and
**root motion** (the clip moves the character).

## Feet, heads and ragdolls
Add these components to a character:
- **FootIK**: feet stand on slopes and steps instead of floating or sinking.
- **LookAt**: the head turns toward the player, the camera or a point.
- **IKTarget**: on any entity, pulls a hand or foot to it (grab a handle, rest a hand on a table).
- **Ragdoll**: *active* makes the body go limp and fall with physics; off blends back to animation.
- **SpringBones**: hair, tails, capes and ears swing and react to the wind.

## Timelines and cutscenes
A **timeline** moves things over time: a door that opens, a camera flight, a short scene with characters.
1. `timeline.new timelines/intro.timeline.json 10` makes an empty 10 second timeline.
2. Add a **Director** component to an entity and set its *timeline* to that file. *playOnStart* plays it when the
   game starts.
3. **View > Content > Timeline** (with the Director selected) shows its **tracks**. Add keys: press **Record**, then change
   things in the Inspector (move the camera, change a light's colour): each change becomes a key at the playhead.
4. Other tracks play an animation on a character, a sound or music, switch cameras, turn entities on and off, or
   send an event to scripts (`events.on("timeline", function(director, name) ... end)`).

Players skip a cutscene with Enter, Space, pad **A** or **Start** (the *skip_cutscene* action), if it is skippable.
From scripts: `timeline.play(director)`, `timeline.stop(director)`.

## 2D animation
Sprites animate from Aseprite exports (a PNG with a `.json`): a **SpriteAnimator** plays their tagged clips
(idle, run, jump). The 2D platformer template's hero is an example (`assets/hero.json`).

See also: [AI and navigation](ai-and-navigation.md), [Scripting in Luau](scripting-luau.md).
