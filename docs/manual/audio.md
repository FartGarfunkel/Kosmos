# Audio

Kosmos plays sound files (WAV, MP3, FLAC, OGG) and also **makes sound itself**: hundreds of synthesised effects, live
ambience, and music composed while you play, so a game has sound before you have recorded anything.

## Sounds in the world
**Create > Audio > Sound source** places an entity with an **AudioSource**:
- *clip*: a file in your project (`assets/sounds/bell.ogg`) or a built-in synth sound (`synth:door_open`).
  `audio.list synth` in the Console lists them; `audio.play synth:door_open` plays one to hear it.
- *volume*, *pitch*, and *pitchRandom* / *volumeRandom* so a repeated sound never sounds quite the same.
- *loop*, *autoplay* (starts when play starts), *bus* (sfx, music, ambience, voice, ui).
- *3D*: *spatial* places the sound at the entity; *minDistance* (full volume within), *maxDistance* (silent beyond),
  *rolloff*, *doppler*, *reverb*.

A *clip* may name several files (`a.wav|b.wav`): each play picks one, never the same twice in a row.

## Music
- **Create > Audio > Music zone**: where the player is, this music plays. *mood* is a mood or style
  (`audio.list moods`), or a music file; *radius* (0: everywhere), *priority* when zones overlap, *fade*, and *sync*
  (change now, or on the next beat or bar).
- The music is composed live from the mood, so it doesn't loop the same few minutes. *seed* fixes one piece.
- Intensity: `audio.intensity 0.8` (Luau `audio.intensity(0.8)`) brings in drums and combat layers; an
  **AdaptiveMusic** component drives it from danger, health and weather by itself.
- `audio.stinger victory` plays a short piece over the music, in its key.

## Ambience and places
- **AmbienceBed** (Add component): a live soundscape (*preset*: wind, lush, cave, stormy, frozen, space, a ship
  inside...) heard within a *radius*. `audio.list beds` lists them.
- The engine listens to where the player is: caves, rooms and open sky get the right echo by themselves. A
  **ReverbZone** box or sphere sets a place's echo by hand. Under water everything sounds muffled.
- Sounds behind walls and hills are quieter and duller.

## Game sounds that come by themselves
Footsteps and landings by surface (grass, rock, metal, wood), impacts, skidding tyres, car engines from their speed
and revs, wind, rain and thunder with the weather, creature calls. Nothing to set up.

## From scripts
```
audio.play("synth:pickup_chime")                                   -- flat
audio.play("assets/sounds/bell.ogg", { entity = self.entity })     -- at an entity, 3D
audio.music("battle")                                              -- change the mood
audio.say("Hello there!", self.entity, "Mira")                     -- a babbled line with a caption
```

## Volumes
Players set master, music, effects, ambience, voice and UI volumes in **Options > Audio**. In the editor, the
**Audio** panel (View menu) shows the buses, the music, and effects on each bus (reverb, EQ, filters, compressor,
delay...). `audio.status` lists what is playing.

See also: [Scripting in Luau](scripting-luau.md), [Game UI](game-ui.md) (captions).
