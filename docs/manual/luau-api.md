# The Luau API list

Every global, library and type a Luau script can use, as the engine defines it for its type checker. This page is
made from the definitions `script.defs` writes (`types/kosmos.d.luau` in your project; the engine's hand-written
part is `data/luau/kosmos.d.luau`, the component classes come from the running engine). To make it again after the
engine changes: run `script.defs` and turn that file into this page.

How to read a line: `name: (argument: type, optional: type?) -> result`. A `?` means the value may be left out (or
may be nil). `{ T }` is a list of T, `{ [string]: T }` a table with text keys. Examples and explanations are in
[Scripting in Luau](scripting-luau.md); **Help > Reference** has every component setting with its range and default.

## Global functions

- `vec3(x: number?, y: number?, z: number?): vec3`
- `spawn(fn: (...any) -> (), ...: any): thread`
- `wait(seconds: number?): ()`
- `require(name: string): any`
- `run(command: string): any`
- `log(...: any): ()`
- `warn(...: any): ()`
- `autoload(name: string): { [string]: any }?` autoload scripts (entity-less, project.json "autoload" or scripts/autoload/): another one's instance table

## Libraries

### quat
- `identity: quat`
- `new: (w: number, x: number, y: number, z: number) -> quat`
- `euler: ((x: number, y: number?, z: number?) -> quat) & ((degrees: vec3) -> quat)`
- `axisAngle: (axis: vec3, degrees: number) -> quat`
- `lookAt: (forward: vec3, up: vec3?) -> quat`
- `fromTo: (a: vec3, b: vec3) -> quat`

### scene
- `time: number`
- `name: string`
- `path: string`
- `playing: boolean`
- `find: (name: string) -> Entity?`
- `get: (idOrName: number | string) -> Entity?`
- `create: (name: string, localPos: vec3?, parent: Entity?) -> Entity`
- `spawn: (prefabOrModel: string, localPos: vec3?, parent: Entity?, rot: quat?) -> Entity?`
- `destroy: (e: Entity) -> ()`
- `all: (componentType: string?) -> { Entity }`
- `raycast: (origin: vec3, dir: vec3, max: number?) -> RayHit?`
- `player: (index: number?) -> Entity?`
- `selected: () -> Entity?`
- `frame: () -> Entity?`
- `tagged: (tag: string) -> { Entity }`

### input
- `value: (action: string, player: number?) -> number`
- `down: (action: string, player: number?) -> boolean`
- `pressed: (action: string, player: number?) -> boolean`
- `axis: (negative: string, positive: string, player: number?) -> number`
- `key: (name: string) -> boolean`
- `keyPressed: (name: string) -> boolean`
- `mouse: (button: string?) -> boolean`
- `mousePressed: (button: string?) -> boolean`
- `mouseDelta: () -> (number, number)`
- `enabled: (player: number?) -> boolean`

### physics
`QueryOptions = { ignore: (Entity | { Entity })?, ignoreSelf: boolean?, layers: { string }?, sensors: boolean? }`:
`ignore` skips an entity or a list of them, each with its character capsule and its children (a tool in the hand);
`ignoreSelf = true` skips the calling script's own entity the same way.
- `raycast: (origin: vec3, dir: vec3, max: number?, opts: QueryOptions?) -> RayHit?`
- `raycastAll: (origin: vec3, dir: vec3, max: number?, opts: QueryOptions?) -> { RayHit }`
- `sphereCast: (origin: vec3, radius: number, dir: vec3, max: number?, opts: QueryOptions?) -> RayHit?`
- `overlapSphere: (centre: vec3, radius: number, opts: QueryOptions?) -> { Entity }`
- `overlapBox: (centre: vec3, half: vec3, rot: quat?, opts: QueryOptions?) -> { Entity }`
- `gravity: (at: vec3?) -> vec3`
- `setLayersCollide: (a: string, b: string, on: boolean) -> ()`
- `impulse: (e: Entity, v: vec3) -> ()`

### audio
- `play: (clip: string, opts: AudioOptions?) -> number`
- `stop: (handle: number, fade: number?) -> ()`
- `stopAll: () -> ()`
- `playing: (handle: number) -> boolean`
- `volume: (handle: number, v: number) -> ()`
- `pitch: (handle: number, p: number) -> ()`
- `music: (mood: string?, fade: number?, seed: number?, when: ("now" | "beat" | "bar" | "end")?) -> ()`
- `intensity: (level: number?) -> number`
- `stinger: (name: string, when: ("beat" | "bar" | "now")?) -> ()`
- `bed: (preset: string, level: number?) -> ()`
- `ui: (clip: string, volume: number?) -> number`
- `say: (text: string, entity: Entity?, speaker: string?) -> number`
- `line: (clip: string, caption: string, speaker: string?, entity: Entity?) -> number`
- `creature: (entity: Entity, species: string, kind: string?, size: number?) -> number`
- `fx: (bus: string, fxType: string, params: { [string]: number }?) -> number`
- `fxSet: (bus: string, slot: number, param: string, value: number) -> ()`
- `fxClear: (bus: string) -> ()`
- `env: () -> { estimate: number, zone: string, enclosure: number, sky: number, walls: number, underwater: boolean }`

### terrain
- `dig: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number`
- `add: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number`
- `flatten: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number`
- `paint: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number`
- `smooth: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number`
- `ground: (pos: vec3) -> (vec3?, vec3?)`
- `density: (pos: vec3) -> number`

### timer
- `after: (seconds: number, fn: () -> ()) -> number`
- `every: (seconds: number, fn: () -> ()) -> number`
- `cancel: (id: number) -> ()`
- `now: () -> number`

### events
- `on: (name: string, fn: (...any) -> ()) -> number`
- `off: (id: number) -> ()`
- `emit: (name: string, ...any) -> number`

### json
- `encode: (value: any, pretty: boolean?) -> string`
- `decode: (text: string) -> any`

### files
- `read: (projectPath: string) -> string?`
- `write: (projectPath: string, text: string) -> boolean`
- `exists: (projectPath: string) -> boolean`
- `list: (projectDir: string) -> { string }`

### engine
- `dt: number`
- `time: number`
- `frame: number`
- `fps: number`
- `playing: boolean`
- `paused: boolean`
- `mode: string`
- `project: string`
- `server: boolean`

### editor
editor tool scripts (tools/*.lua): only while editing

- `selection: () -> { Entity }`
- `select: (entities: { Entity } | Entity | nil) -> ()`
- `toast: (text: string, kind: ("info" | "ok" | "warning" | "error")?) -> ()`
- `camera: () -> (vec3, quat)`
- `undo: (label: string, fn: () -> ()) -> ()`
- `editing: boolean`

### health
- `damage: (e: Entity, amount: number, opts: { [string]: any }?) -> number`
- `heal: (e: Entity, amount: number) -> number`
- `kill: (e: Entity, source: Entity?) -> ()`
- `revive: (e: Entity, fraction: number?) -> ()`
- `get: (e: Entity) -> { current: number, max: number, dead: boolean, armour: number }`
- `explode: (pos: vec3, opts: { [string]: any }?) -> number`
- `hitscan: (origin: vec3, dir: vec3, max: number?, ignore: Entity?) -> HitInfo?`

### items
- `give: (e: Entity, id: string, n: number?) -> number`
- `take: (e: Entity, idOrTag: string, n: number?) -> number`
- `count: (e: Entity, idOrTag: string) -> number`
- `list: (e: Entity) -> { any }`
- `def: (id: string) -> ItemDef?` an item's definition: `id, name, desc, stack, weight, tags, equip, stats, use, color, rarity, data, model, icon, file` (`model`: what it looks like, for a tool in the hand)
- `use: (e: Entity, slot: number) -> boolean`
- `equip: (e: Entity, slot: number) -> boolean`
- `unequip: (e: Entity, slotName: string) -> boolean`
- `drop: (e: Entity, slot: number, n: number?) -> Entity?`
- `spawn: (id: string, n: number, pos: vec3) -> Entity?`
- `move: (from: Entity, i: number, to: Entity, j: number, n: number?) -> boolean`
- `craft: (e: Entity, recipe: string, times: number?) -> (boolean, string?)`
- `canCraft: (e: Entity, recipe: string) -> (boolean, { [string]: number }?)`
- `recipes: (station: string?) -> { any }`
- `open: (container: Entity, player: number?) -> ()`

### stats
- `get: (e: Entity, stat: string, default: number?) -> number`
- `base: (e: Entity, stat: string, value: number) -> ()`
- `mod: (e: Entity, stat: string, op: "add" | "pct" | "set", value: number, seconds: number?, source: string?) -> ()`
- `unmod: (e: Entity, source: string) -> ()`
- `explain: (e: Entity, stat: string) -> string`
- `effect: (e: Entity, id: string, seconds: number?, level: number?, source: string?) -> ()`
- `clear: (e: Entity, id: string?) -> ()`
- `effectTime: (e: Entity, id: string) -> number`

### dice
- `roll: (expr: string, stream: string?) -> (number, { number }, string)`
- `d20: (modifier: number?, advantage: number?) -> number`
- `seed: (n: number?) -> ()`

### ai
- `action: (name: string, fn: (entity: Entity, ports: { [string]: any }, first: boolean, dt: number) -> any, ports: { string }?) -> ()`
- `condition: (name: string, fn: (entity: Entity, ports: { [string]: any }) -> boolean, ports: { string }?) -> ()`
- `get: (e: Entity, key: string) -> any`
- `set: (e: Entity, key: string, value: any) -> ()`
- `target: (e: Entity) -> Entity?`
- `noise: (pos: vec3, radius: number, source: Entity?, kind: string?) -> ()`
- `canSee: (a: Entity, b: Entity) -> boolean`
- `hostile: (a: Entity, b: Entity) -> boolean`
- `faction: (e: Entity) -> string`

### water
- `at: (pos: vec3) -> { inWater: boolean, depth: number, surface: number, up: vec3, flow: vec3, density: number, volume: Entity? }`

### timeline
timelines (engine/timeline.h): a Director entity's cutscene; events.on("timeline", function(director, name, data, time))

- `play: (director: Entity | number, from: number?) -> boolean`
- `stop: (director: Entity | number) -> boolean`
- `skip: (director: Entity | number) -> boolean`
- `seek: (director: Entity | number, t: number) -> boolean`
- `time: (director: Entity | number) -> number`
- `playing: (director: Entity | number) -> boolean`

### interact
- `target: (player: number?) -> Entity?`
- `use: (user: Entity, target: Entity) -> (boolean, string?)`

### kit
- `send: (name: string, entity: Entity, other: Entity?, args: any?) -> ()`
- `floatText: (pos: vec3, text: string, colour: vec3?, seconds: number?) -> ()`

### ui
The game UI (data model values, documents, events). `player`: 1-based, nil = everyone. `doc`: `"ui/hud.rml"`, its file
name (`"hud.rml"`) or `"*"`.
- `set: (path: string, value: any, player: any?) -> ()` a model value (`"pk.name"`; tables become objects/lists). Or
  `set(doc, key, value)`: for the players who have that document open (everyone if nobody has)
- `get: (path: string, player: (number | string)?) -> any` (or `get(doc, key)`)
- `open: (document: string, player: number?) -> number`, `close: (document: string?, player: number?) -> ()`,
  `toggle: (document: string, player: number?) -> ()`, `isOpen: (document: string, player: number?) -> boolean`
- `notify: (text: string, seconds: number?, player: number?) -> ()`, `caption: (text: string, speaker: string?, seconds: number?, player: number?) -> ()`
- `on: (doc: string, id: string, event: string, fn: (ev: UiEvent) -> ()) -> number` hear the UI: `event` is a DOM
  event (`click`, `focus`, `blur`, `change`, `submit`, `keydown`, `mouseover`...) on the element `id` (or inside it;
  `"*"`: any), or an action word a document sends (`onclick="buy sword"` -> `"buy"`; `"var:<root>"`: a two-way
  binding changed). `ev = { doc, id, event, action, args, value, player }`. Handlers go with the script instance that
  made them, and run between frames (closing the document from one is fine)
- `off: (handle: number) -> ()`
- `emit: (action: string, ...any) -> ()` run an action as if a document sent it (built-ins too: `open`, `close`...)

### store
- `unlock: (id: string) -> boolean`
- `lock: (id: string) -> boolean`
- `progress: (id: string, cur: number, max: number?) -> ()`
- `unlocked: (id: string) -> boolean`
- `achievements: () -> { Achievement }`
- `stat: (name: string) -> number`
- `setStat: (name: string, value: number) -> ()`
- `addStat: (name: string, delta: number?) -> ()`
- `stats: () -> { [string]: number }`
- `submitScore: (board: string, score: number, fn: ((ScoreList) -> ())?) -> ()`
- `scores: (board: string, opts: { range: ("global" | "around" | "friends")?, count: number? } | ((ScoreList) -> ()), fn: ((ScoreList) -> ())?) -> ()`
- `presence: (key: string, value: string?) -> ()`
- `user: () -> string`
- `friends: () -> { { id: string, name: string, online: boolean, playing: boolean } }`
- `invite: (friendId: string?) -> boolean`
- `connect: () -> string`
- `lobbies: (fn: (ok: boolean, lobbies: { Lobby }, err: string) -> ()) -> ()`
- `createLobby: (opts: { max: number?, public: boolean? }?, fn: ((ok: boolean, lobby: Lobby, err: string) -> ())?) -> ()`
- `joinLobby: (id: string, fn: ((ok: boolean, lobby: Lobby, err: string) -> ())?) -> ()`
- `backend: () -> string`
- `cloudSync: () -> { [string]: any }`

### tween
- `to: (e: Entity, prop: string, value: any, seconds: number, ease: string?, opts: { [string]: any }?) -> number`
- `from: (e: Entity, prop: string, startValue: any, seconds: number, ease: string?, opts: { [string]: any }?) -> number`
- `sequence: (steps: { any }, opts: { [string]: any }?) -> number`
- `cancel: (idOrEntity: number | Entity, prop: string?) -> number`
- `active: (id: number) -> boolean`
- `pause: (id: number, on: boolean?) -> ()`
- `ease: (name: string, t: number) -> number`
- `count: () -> number`

### http
- `get: (url: string, fn: ((HttpResponse) -> ())?, opts: { [string]: any }?) -> number`
- `post: (url: string, body: string | { [any]: any }, fn: ((HttpResponse) -> ())?, opts: { [string]: any }?) -> number`
- `request: (req: { [string]: any }, fn: ((HttpResponse) -> ())?) -> number`
- `pending: () -> number`

### cursor
- `set: (image: string?, hotX: number?, hotY: number?) -> boolean`
- `define: (name: string, image: string, hotX: number?, hotY: number?) -> boolean`

## Types

### vec3
- `x: number`
- `y: number`
- `z: number`
- `function length(self): number`
- `function normalized(self): vec3`
- `function dot(self, other: vec3): number`
- `function cross(self, other: vec3): vec3`
- `function distance(self, other: vec3): number`
- `function lerp(self, other: vec3, t: number): vec3`
- `function __add(self, other: vec3): vec3`
- `function __sub(self, other: vec3): vec3`
- `function __mul(self, other: vec3 | number): vec3`
- `function __div(self, other: vec3 | number): vec3`
- `function __unm(self): vec3`

### quat
- `w: number`
- `x: number`
- `y: number`
- `z: number`
- `forward: vec3`
- `right: vec3`
- `up: vec3`
- `function inverse(self): quat`
- `function slerp(self, other: quat, t: number): quat`
- `function euler(self): vec3`
- `function __mul(self, other: quat): quat`
- `function __mul(self, other: vec3): vec3`

### Component
- `entity: Entity`
- `type: string`
- `fields: { string }`

### Entity
- `id: number`
- `tags: { string }`
- `function hasTag(self, tag: string): boolean`
- `function addTag(self, tag: string): boolean`
- `function removeTag(self, tag: string): boolean`
- `name: string`
- `enabled: boolean`
- `parent: Entity?`
- `children: { Entity }`
- `position: vec3`
- `rotation: quat`
- `scale: vec3`
- `worldPosition: vec3`
- `worldRotation: quat`
- `framePosition: vec3`
- `forward: vec3`
- `right: vec3`
- `up: vec3`
- `velocity: vec3`
- `angularVelocity: vec3`
- `mass: number`
- `grounded: boolean`
- `script: string?`
- `behaviour: string?`
- `props: { [string]: any }`
- `components: { string }`
- `valid: boolean`
- `function get(self, what: string): any`
- `function set(self, what: string, value: any): ()`
- `function has(self, componentType: string): boolean`
- `function component(self, componentType: "Body"): BodyComponent?`
- `function add(self, componentType: "Body", fields: { [string]: any }?): BodyComponent`
- `function component(self, componentType: "Terrain"): TerrainComponent?`
- `function add(self, componentType: "Terrain", fields: { [string]: any }?): TerrainComponent`
- `function component(self, componentType: "Atmosphere"): AtmosphereComponent?`
- `function add(self, componentType: "Atmosphere", fields: { [string]: any }?): AtmosphereComponent`
- `function component(self, componentType: "Star"): StarComponent?`
- `function add(self, componentType: "Star", fields: { [string]: any }?): StarComponent`
- `function component(self, componentType: "Grid"): GridComponent?`
- `function add(self, componentType: "Grid", fields: { [string]: any }?): GridComponent`
- `function component(self, componentType: "RigidBody"): RigidBodyComponent?`
- `function add(self, componentType: "RigidBody", fields: { [string]: any }?): RigidBodyComponent`
- `function component(self, componentType: "Script"): ScriptComponent?`
- `function add(self, componentType: "Script", fields: { [string]: any }?): ScriptComponent`
- `function component(self, componentType: "World"): WorldComponent?`
- `function add(self, componentType: "World", fields: { [string]: any }?): WorldComponent`
- `function component(self, componentType: "DayCycle"): DayCycleComponent?`
- `function add(self, componentType: "DayCycle", fields: { [string]: any }?): DayCycleComponent`
- `function component(self, componentType: "PrefabLink"): PrefabLinkComponent?`
- `function add(self, componentType: "PrefabLink", fields: { [string]: any }?): PrefabLinkComponent`
- `function component(self, componentType: "SpawnPoint"): SpawnPointComponent?`
- `function add(self, componentType: "SpawnPoint", fields: { [string]: any }?): SpawnPointComponent`
- `function component(self, componentType: "Climate"): ClimateComponent?`
- `function add(self, componentType: "Climate", fields: { [string]: any }?): ClimateComponent`
- `function component(self, componentType: "SpringBones"): SpringBonesComponent?`
- `function add(self, componentType: "SpringBones", fields: { [string]: any }?): SpringBonesComponent`
- `function component(self, componentType: "SpringCollider"): SpringColliderComponent?`
- `function add(self, componentType: "SpringCollider", fields: { [string]: any }?): SpringColliderComponent`
- `function component(self, componentType: "AudioSource"): AudioSourceComponent?`
- `function add(self, componentType: "AudioSource", fields: { [string]: any }?): AudioSourceComponent`
- `function component(self, componentType: "AudioListener"): AudioListenerComponent?`
- `function add(self, componentType: "AudioListener", fields: { [string]: any }?): AudioListenerComponent`
- `function component(self, componentType: "AmbienceBed"): AmbienceBedComponent?`
- `function add(self, componentType: "AmbienceBed", fields: { [string]: any }?): AmbienceBedComponent`
- `function component(self, componentType: "MusicZone"): MusicZoneComponent?`
- `function add(self, componentType: "MusicZone", fields: { [string]: any }?): MusicZoneComponent`
- `function component(self, componentType: "ReverbZone"): ReverbZoneComponent?`
- `function add(self, componentType: "ReverbZone", fields: { [string]: any }?): ReverbZoneComponent`
- `function component(self, componentType: "AdaptiveMusic"): AdaptiveMusicComponent?`
- `function add(self, componentType: "AdaptiveMusic", fields: { [string]: any }?): AdaptiveMusicComponent`
- `function component(self, componentType: "NetObject"): NetObjectComponent?`
- `function add(self, componentType: "NetObject", fields: { [string]: any }?): NetObjectComponent`
- `function component(self, componentType: "Vehicle"): VehicleComponent?`
- `function add(self, componentType: "Vehicle", fields: { [string]: any }?): VehicleComponent`
- `function component(self, componentType: "Ladder"): LadderComponent?`
- `function add(self, componentType: "Ladder", fields: { [string]: any }?): LadderComponent`
- `function component(self, componentType: "PhysicsSurface"): PhysicsSurfaceComponent?`
- `function add(self, componentType: "PhysicsSurface", fields: { [string]: any }?): PhysicsSurfaceComponent`
- `function component(self, componentType: "HoverCraft"): HoverCraftComponent?`
- `function add(self, componentType: "HoverCraft", fields: { [string]: any }?): HoverCraftComponent`
- `function component(self, componentType: "Flyer"): FlyerComponent?`
- `function add(self, componentType: "Flyer", fields: { [string]: any }?): FlyerComponent`
- `function component(self, componentType: "Ship"): ShipComponent?`
- `function add(self, componentType: "Ship", fields: { [string]: any }?): ShipComponent`
- `function component(self, componentType: "SpaceFrame"): SpaceFrameComponent?`
- `function add(self, componentType: "SpaceFrame", fields: { [string]: any }?): SpaceFrameComponent`
- `function component(self, componentType: "CameraRig"): CameraRigComponent?`
- `function add(self, componentType: "CameraRig", fields: { [string]: any }?): CameraRigComponent`
- `function component(self, componentType: "Joint"): JointComponent?`
- `function add(self, componentType: "Joint", fields: { [string]: any }?): JointComponent`
- `function component(self, componentType: "MeshRenderer"): MeshRendererComponent?`
- `function add(self, componentType: "MeshRenderer", fields: { [string]: any }?): MeshRendererComponent`
- `function component(self, componentType: "Light"): LightComponent?`
- `function add(self, componentType: "Light", fields: { [string]: any }?): LightComponent`
- `function component(self, componentType: "Animator"): AnimatorComponent?`
- `function add(self, componentType: "Animator", fields: { [string]: any }?): AnimatorComponent`
- `function component(self, componentType: "BlendShapes"): BlendShapesComponent?`
- `function add(self, componentType: "BlendShapes", fields: { [string]: any }?): BlendShapesComponent`
- `function component(self, componentType: "Camera"): CameraComponent?`
- `function add(self, componentType: "Camera", fields: { [string]: any }?): CameraComponent`
- `function component(self, componentType: "ParticleEmitter"): ParticleEmitterComponent?`
- `function add(self, componentType: "ParticleEmitter", fields: { [string]: any }?): ParticleEmitterComponent`
- `function component(self, componentType: "Weather"): WeatherComponent?`
- `function add(self, componentType: "Weather", fields: { [string]: any }?): WeatherComponent`
- `function component(self, componentType: "Clouds"): CloudsComponent?`
- `function add(self, componentType: "Clouds", fields: { [string]: any }?): CloudsComponent`
- `function component(self, componentType: "Decal"): DecalComponent?`
- `function add(self, componentType: "Decal", fields: { [string]: any }?): DecalComponent`
- `function component(self, componentType: "Trail"): TrailComponent?`
- `function add(self, componentType: "Trail", fields: { [string]: any }?): TrailComponent`
- `function component(self, componentType: "Rings"): RingsComponent?`
- `function add(self, componentType: "Rings", fields: { [string]: any }?): RingsComponent`
- `function component(self, componentType: "Look"): LookComponent?`
- `function add(self, componentType: "Look", fields: { [string]: any }?): LookComponent`
- `function component(self, componentType: "NavAgent"): NavAgentComponent?`
- `function add(self, componentType: "NavAgent", fields: { [string]: any }?): NavAgentComponent`
- `function component(self, componentType: "NavLink"): NavLinkComponent?`
- `function add(self, componentType: "NavLink", fields: { [string]: any }?): NavLinkComponent`
- `function component(self, componentType: "Sprite"): SpriteComponent?`
- `function add(self, componentType: "Sprite", fields: { [string]: any }?): SpriteComponent`
- `function component(self, componentType: "SpriteAnimator"): SpriteAnimatorComponent?`
- `function add(self, componentType: "SpriteAnimator", fields: { [string]: any }?): SpriteAnimatorComponent`
- `function component(self, componentType: "Tilemap"): TilemapComponent?`
- `function add(self, componentType: "Tilemap", fields: { [string]: any }?): TilemapComponent`
- `function component(self, componentType: "Camera2D"): Camera2DComponent?`
- `function add(self, componentType: "Camera2D", fields: { [string]: any }?): Camera2DComponent`
- `function component(self, componentType: "Light2D"): Light2DComponent?`
- `function add(self, componentType: "Light2D", fields: { [string]: any }?): Light2DComponent`
- `function component(self, componentType: "Body2D"): Body2DComponent?`
- `function add(self, componentType: "Body2D", fields: { [string]: any }?): Body2DComponent`
- `function component(self, componentType: "Collider2D"): Collider2DComponent?`
- `function add(self, componentType: "Collider2D", fields: { [string]: any }?): Collider2DComponent`
- `function component(self, componentType: "Joint2D"): Joint2DComponent?`
- `function add(self, componentType: "Joint2D", fields: { [string]: any }?): Joint2DComponent`
- `function component(self, componentType: "UIDocument"): UIDocumentComponent?`
- `function add(self, componentType: "UIDocument", fields: { [string]: any }?): UIDocumentComponent`
- `function component(self, componentType: "Scatter"): ScatterComponent?`
- `function add(self, componentType: "Scatter", fields: { [string]: any }?): ScatterComponent`
- `function component(self, componentType: "Spline"): SplineComponent?`
- `function add(self, componentType: "Spline", fields: { [string]: any }?): SplineComponent`
- `function component(self, componentType: "RoadGenerator"): RoadGeneratorComponent?`
- `function add(self, componentType: "RoadGenerator", fields: { [string]: any }?): RoadGeneratorComponent`
- `function component(self, componentType: "FootIK"): FootIKComponent?`
- `function add(self, componentType: "FootIK", fields: { [string]: any }?): FootIKComponent`
- `function component(self, componentType: "LookAt"): LookAtComponent?`
- `function add(self, componentType: "LookAt", fields: { [string]: any }?): LookAtComponent`
- `function component(self, componentType: "IKTarget"): IKTargetComponent?`
- `function add(self, componentType: "IKTarget", fields: { [string]: any }?): IKTargetComponent`
- `function component(self, componentType: "Ragdoll"): RagdollComponent?`
- `function add(self, componentType: "Ragdoll", fields: { [string]: any }?): RagdollComponent`
- `function component(self, componentType: "Director"): DirectorComponent?`
- `function add(self, componentType: "Director", fields: { [string]: any }?): DirectorComponent`
- `function component(self, componentType: "Interactable"): InteractableComponent?`
- `function add(self, componentType: "Interactable", fields: { [string]: any }?): InteractableComponent`
- `function component(self, componentType: "Health"): HealthComponent?`
- `function add(self, componentType: "Health", fields: { [string]: any }?): HealthComponent`
- `function component(self, componentType: "Inventory"): InventoryComponent?`
- `function add(self, componentType: "Inventory", fields: { [string]: any }?): InventoryComponent`
- `function component(self, componentType: "Equipment"): EquipmentComponent?`
- `function add(self, componentType: "Equipment", fields: { [string]: any }?): EquipmentComponent`
- `function component(self, componentType: "ItemPickup"): ItemPickupComponent?`
- `function add(self, componentType: "ItemPickup", fields: { [string]: any }?): ItemPickupComponent`
- `function component(self, componentType: "CraftingStation"): CraftingStationComponent?`
- `function add(self, componentType: "CraftingStation", fields: { [string]: any }?): CraftingStationComponent`
- `function component(self, componentType: "Stats"): StatsComponent?`
- `function add(self, componentType: "Stats", fields: { [string]: any }?): StatsComponent`
- `function component(self, componentType: "WaterVolume"): WaterVolumeComponent?`
- `function add(self, componentType: "WaterVolume", fields: { [string]: any }?): WaterVolumeComponent`
- `function component(self, componentType: "Perception"): PerceptionComponent?`
- `function add(self, componentType: "Perception", fields: { [string]: any }?): PerceptionComponent`
- `function component(self, componentType: "Brain"): BrainComponent?`
- `function add(self, componentType: "Brain", fields: { [string]: any }?): BrainComponent`
- `function component(self, componentType: "SoftBody"): SoftBodyComponent?`
- `function add(self, componentType: "SoftBody", fields: { [string]: any }?): SoftBodyComponent`
- `function component(self, componentType: "VehicleDamage"): VehicleDamageComponent?`
- `function add(self, componentType: "VehicleDamage", fields: { [string]: any }?): VehicleDamageComponent`
- `function component(self, componentType: "VehiclePart"): VehiclePartComponent?`
- `function add(self, componentType: "VehiclePart", fields: { [string]: any }?): VehiclePartComponent`
- `function component(self, componentType: "Plant"): PlantComponent?`
- `function add(self, componentType: "Plant", fields: { [string]: any }?): PlantComponent`
- `function component(self, componentType: "Creature"): CreatureComponent?`
- `function add(self, componentType: "Creature", fields: { [string]: any }?): CreatureComponent`
- `function component(self, componentType: "Fauna"): FaunaComponent?`
- `function add(self, componentType: "Fauna", fields: { [string]: any }?): FaunaComponent`
- `function component(self, componentType: "Streamed"): StreamedComponent?`
- `function add(self, componentType: "Streamed", fields: { [string]: any }?): StreamedComponent`
- `function component(self, componentType: "StreamAnchor"): StreamAnchorComponent?`
- `function add(self, componentType: "StreamAnchor", fields: { [string]: any }?): StreamAnchorComponent`
- `function add(self, componentType: string, fields: { [string]: any }?): Component`
- `function remove(self, componentType: string): ()`
- `function component(self, componentType: string): Component?`
- `function destroy(self): ()`
- `function find(self, name: string): Entity?`
- `function child(self, index: number): Entity?`
- `function setParent(self, parent: Entity?, keepWorld: boolean?): ()`
- `function impulse(self, v: vec3): ()`
- `function force(self, v: vec3): ()`
- `function drive(self, throttle: number, steer: number, brake: number?, handbrake: number?): ()`
- `function vehicle(self): { [string]: any }?`
- `function motor(self, mode: "off" | "velocity" | "position", target: number?, maxForce: number?): ()`
- `function jointValue(self): number`
- `function send(self, method: string, ...: any): any`
- `function play(self, clip: string, opts: AudioOptions?): number`
- `function lookAt(self, target: vec3 | Entity, up: vec3?): ()`
- `function translate(self, v: vec3, ownAxes: boolean?): ()`
- `function rotate(self, axis: vec3, degrees: number, world: boolean?): ()`
- `function toWorld(self, p: vec3): vec3`
- `function toLocal(self, p: vec3): vec3`
- `function distance(self, to: vec3 | Entity): number`
- `function isValid(self): boolean`

## Components

`entity:component("Light")` returns one of these; its fields read and write the component's settings (the
Inspector shows the same ones). `entity:get("Light.intensity")` and `entity:set("Light.intensity", 3)` do the same
by name.

- **Body** (`BodyComponent`): `kind`, `radius`, `mu`, `onRails`, `a`, `e`, `inc`, `lan`, `argp`, `M0`, `period`, `tilt`, `phase`
- **Terrain** (`TerrainComponent`): `shape`, `style`, `seed`, `genVersion`, `radius`, `voxel`, `lodDistance`, `continentFreq`, `continentHeight`, `mountainFreq`, `mountainHeight`, `hillHeight`, `detailHeight`, `warp`, `maxHeight`, `maxDepth`, `caves`, `ores`, `soilDepth`, `ocean`, `seaLevel`, `waterColor`, `snowLine`, `grassColor`, `soilColor`, `rockColor`, `sandColor`, `snowColor`, `heightmap`, `hmPixel`, `hmHeight`, `hmOffset`, `hmBlend`, `hmTile`, `hmFade`
- **Atmosphere** (`AtmosphereComponent`): `height`, `rayleigh`, `density`, `mie`
- **Star** (`StarComponent`): `temperature`, `intensity`
- **Grid** (`GridComponent`): `voxelSize`, `style`, `physicsMode`, `renderMode`, `castShadows`, `density`, `destructible`, `anchor`, `anchorLayers`, `maxPieces`, `debrisVoxels`, `debrisLifetime`, `lifetime`, `splitFrom`, `splitOffset`
- **RigidBody** (`RigidBodyComponent`): `shape`, `size`, `hulls`, `continuous`, `motion`, `density`, `friction`, `restitution`, `color`, `layer`, `isSensor`, `triggerTags`
- **Script** (`ScriptComponent`): `behaviour`
- **World** (`WorldComponent`): `gravity`
- **DayCycle** (`DayCycleComponent`): `dayLength`, `timeOfDay`, `tilt`, `distance`
- **PrefabLink** (`PrefabLinkComponent`): `path`
- **SpawnPoint** (`SpawnPointComponent`): `team`
- **Climate** (`ClimateComponent`): `simulate`, `seed`, `temperature`, `latitude`, `seasonSwing`, `yearLength`, `humidity`, `windSpeed`, `windHeading`, `gustiness`, `storminess`, `systemSize`, `shelter`, `force`, `forceIntensity`, `timeOffset`
- **SpringBones** (`SpringBonesComponent`): `chains`, `stiffness`, `stiffnessTip`, `drag`, `gravity`, `wind`, `radius`, `colliders`, `ground`, `weight`, `lodDistance`, `debug`
- **SpringCollider** (`SpringColliderComponent`): `shape`, `radius`, `height`, `inside`
- **AudioSource** (`AudioSourceComponent`): `clip`, `volume`, `pitch`, `pitchRandom`, `volumeRandom`, `loop`, `autoplay`, `bus`, `spatial`, `minDistance`, `maxDistance`, `rolloff`, `doppler`, `reverb`, `stream`
- **AudioListener** (`AudioListenerComponent`): `active`
- **AmbienceBed** (`AmbienceBedComponent`): `preset`, `volume`, `radius`, `falloff`
- **MusicZone** (`MusicZoneComponent`): `mood`, `radius`, `priority`, `seed`, `fade`, `sync`
- **ReverbZone** (`ReverbZoneComponent`): `preset`, `shape`, `size`, `blend`, `priority`, `wet`, `roomSize`, `damp`, `underwater`
- **AdaptiveMusic** (`AdaptiveMusicComponent`): `explore`, `combat`, `combatRadius`, `calmDelay`, `sync`, `stingers`, `intensity`, `state`
- **NetObject** (`NetObjectComponent`): `owner`, `transform`, `radius`, `priority`, `ownerOnly`
- **Vehicle** (`VehicleComponent`): `mass`, `halfSize`, `comOffset`, `color`, `axles`, `frontAxle`, `rearAxle`, `trackWidth`, `wheelY`, `wheelRadius`, `wheelWidth`, `suspMin`, `suspMax`, `suspFrequency`, `suspDamping`, `antiRoll`, `grip`, `maxSteerDeg`, `brakeTorque`, `handbrakeTorque`, `maxTorque`, `minRpm`, `maxRpm`, `autoGear`, `gears`, `reverseGear`, `finalDrive`, `shiftUpRpm`, `shiftDownRpm`, `clutchStrength`, `drive`, `limitedSlip`, `maxPitchRollDeg`, `friction`, `trailer`, `velocitySteps`
- **Ladder** (`LadderComponent`): `size`, `speed`, `reach`, `visible`
- **PhysicsSurface** (`PhysicsSurfaceComponent`): `surface`
- **HoverCraft** (`HoverCraftComponent`): `size`, `mass`, `hoverHeight`, `spring`, `damping`, `thrust`, `reverse`, `turnRate`, `grip`, `drag`, `overWater`, `color`
- **Flyer** (`FlyerComponent`): `size`, `mass`, `maxSpeed`, `climbSpeed`, `accel`, `turnRate`, `tilt`, `response`, `color`
- **Ship** (`ShipComponent`): `handling`, `size`, `mass`, `seat`, `eye`, `exitPos`, `gear`, `gearSpread`, `gearAuto`, `gearAt`, `interior`, `interiorMin`, `interiorMax`, `interiorGravity`, `dragArea`, `lift`, `pulseSpeed`, `ramp`, `rampFrom`, `rampWidth`, `rampMax`, `color`
- **SpaceFrame** (`SpaceFrameComponent`): (no fields)
- **CameraRig** (`CameraRigComponent`): `mode`, `canToggle`, `fov`, `distance`, `height`, `side`, `radius`, `lag`, `speedBack`, `speedUp`, `fullSpeed`, `fovKick`, `bob`, `landingDip`, `shake`, `seat`, `freeYaw`, `freePitch`, `freeReturn`
- **Joint** (`JointComponent`): `other`, `anchor`, `otherAnchor`, `axis`, `zeroAngle`, `limits`, `limitMin`, `limitMax`, `springFrequency`, `springDamping`, `motor`, `motorTarget`, `motorMaxForce`, `friction`, `breakForce`, `breakTorque`, `broken`
- **MeshRenderer** (`MeshRendererComponent`): `model`, `castShadows`, `decals`, `tint`, `overrideMaterial`, `metallic`, `roughness`, `emissive`, `emissiveStrength`
- **Light** (`LightComponent`): `color`, `intensity`, `range`, `innerCone`, `outerCone`, `castShadows`
- **Animator** (`AnimatorComponent`): `clip`, `speed`, `loop`, `playing`, `crossfade`, `graph`, `rootMotion`
- **BlendShapes** (`BlendShapesComponent`): `replace`, `set`, `names`
- **Camera** (`CameraComponent`): `active`, `priority`, `player`, `fov`, `nearClip`, `orthographic`, `orthoHeight`, `lookAt`
- **ParticleEmitter** (`ParticleEmitterComponent`): `playing`, `rate`, `ratePerMeter`, `burstCount`, `burstInterval`, `duration`, `loop`, `autoDestroy`, `maxParticles`, `shape`, `radius`, `coneAngle`, `boxSize`, `fromSurface`, `mesh`, `speedMin`, `speedMax`, `spread`, `inheritVelocity`, `gravityScale`, `drag`, `windInfluence`, `turbulence`, `turbulenceScale`, `space`, `collide`, `bounce`, `friction`, `collideKill`, `subEmitter`, `subTrigger`, `subCount`, `subInherit`, `lifeMin`, `lifeMax`, `sizeMin`, `sizeMax`, `rotationSpeed`, `randomRotation`, `colorA`, `colorB`, `intensity`, `blend`, `lit`, `facing`, `stretch`, `softness`, `texture`, `flipCols`, `flipRows`, `flipFps`
- **Weather** (`WeatherComponent`): `intensity`, `windSpeed`, `windHeading`, `gustiness`, `radius`, `falloff`, `wetness`, `snowCover`, `haze`, `lightning`
- **Clouds** (`CloudsComponent`): `coverage`, `density`, `altitude`, `thickness`, `scale`, `detail`, `windSpeed`, `windHeading`, `tint`, `shadows`, `quality`
- **Decal** (`DecalComponent`): `texture`, `size`, `color`, `opacity`, `mode`, `emissive`, `normalMap`, `bump`, `angleFade`, `fadeIn`, `lifetime`, `fadeOut`, `frame`, `cols`, `rows`
- **Trail** (`TrailComponent`): `emitting`, `lifetime`, `width`, `widthEnd`, `minDistance`, `mode`, `colorStart`, `colorEnd`, `alphaStart`, `alphaEnd`, `intensity`, `blend`, `texture`
- **Rings** (`RingsComponent`): `inner`, `outer`, `opacity`, `color`, `color2`, `seed`
- **Look** (`LookComponent`): `tonemapper`, `exposureEV`, `contrast`, `saturation`, `temperature`, `tint`, `lift`, `gamma`, `gain`, `fogDensity`, `fogHeight`, `fogFalloff`, `vignette`
- **NavAgent** (`NavAgentComponent`): `mode`, `target`, `targetEntity`, `arrivalDistance`, `wanderRadius`, `pause`, `patrol`, `speed`, `acceleration`, `avoidance`, `size`, `radius`, `height`, `maxClimb`, `maxSlope`
- **NavLink** (`NavLinkComponent`): `kind`, `bidirectional`, `radius`, `enabled`
- **Sprite** (`SpriteComponent`): `texture`, `frame`, `regionX`, `regionY`, `regionW`, `regionH`, `pixelsPerUnit`, `pivotX`, `pivotY`, `flipX`, `flipY`, `color`, `alpha`, `layer`, `order`, `ySort`, `lit`, `emissive`, `normalMap`, `filter`, `parallax`, `repeatX`, `repeatY`
- **SpriteAnimator** (`SpriteAnimatorComponent`): `clip`, `speed`, `loop`, `playing`, `fps`
- **Tilemap** (`TilemapComponent`): `tileset`, `cellSize`, `layer`, `order`, `color`, `alpha`, `collision`, `lit`, `parallax`
- **Camera2D** (`Camera2DComponent`): `size`, `zoom`, `pixelPerfect`, `pixelsPerUnit`, `target`, `offset`, `smoothing`, `limits`, `minX`, `maxX`, `minY`, `maxY`, `background`, `clearBackground`, `player`
- **Light2D** (`Light2DComponent`): `color`, `intensity`, `radius`, `falloff`, `height`, `angle`, `flicker`
- **Body2D** (`Body2DComponent`): `gravityScale`, `linearDamping`, `angularDamping`, `fixedRotation`, `bullet`, `canSleep`, `velocity`
- **Collider2D** (`Collider2DComponent`): `shape`, `size`, `offset`, `radius`, `density`, `friction`, `restitution`, `sensor`, `category`, `mask`
- **Joint2D** (`Joint2DComponent`): `other`, `anchor`, `otherAnchor`, `axis`, `collideConnected`, `limits`, `lower`, `upper`, `motor`, `motorSpeed`, `maxMotorForce`, `stiffness`, `damping`, `length`, `breakForce`
- **UIDocument** (`UIDocumentComponent`): `path`, `visible`, `order`, `worldSpace`, `width`, `height`, `pixelsPerMetre`, `interactive`, `interactDistance`, `emissive`, `player`, `toggleAction`
- **Scatter** (`ScatterComponent`): `kind`, `model`, `species`, `seed`, `density`, `maxDistance`, `fadeStart`, `lodDistance`, `materials`, `minSlope`, `maxSlope`, `slopeFalloff`, `minAltitude`, `maxAltitude`, `altitudeFalloff`, `aboveWater`, `noiseScale`, `noiseThreshold`, `noiseFalloff`, `scaleMin`, `scaleMax`, `randomYaw`, `alignToNormal`, `sink`, `color`, `colorVariation`, `castShadows`, `wind`, `collider`, `colliderRadius`, `colliderHeight`, `colliderRange`, `instances`, `tiles`
- **Spline** (`SplineComponent`): `closed`, `upMode`, `resolution`, `profile`, `width`, `lanes`, `shoulder`, `thickness`, `uvTiling`, `heightOffset`, `drape`, `castShadows`, `collide`, `conform`, `falloff`, `depth`, `flowSpeed`, `repeatModel`, `repeatSpacing`, `repeatOffset`, `repeatBothSides`, `length`
- **RoadGenerator** (`RoadGeneratorComponent`): `seed`, `start`, `heading`, `keepHeading`, `minRadius`, `straightness`, `smoothing`, `lookAhead`, `keepBehind`, `width`, `lanes`, `shoulder`, `falloff`, `poles`, `poleSpacing`, `shape`, `generatedKm`, `viewerKm`, `pieces`
- **FootIK** (`FootIKComponent`): `legs`, `pelvis`, `weight`, `rayUp`, `rayDown`, `maxPelvisDrop`, `footAlign`, `maxFootAngle`, `bodyTilt`, `smoothing`, `lodDistance`, `lockFeet`, `lockMaxSpeed`, `stepStrain`, `stepTime`, `stepHeight`, `debug`
- **LookAt** (`LookAtComponent`): `target`, `bones`, `weight`, `maxAngle`, `speed`, `axis`
- **IKTarget** (`IKTargetComponent`): `character`, `bone`, `weight`, `alignRotation`, `pole`
- **Ragdoll** (`RagdollComponent`): `active`, `blendBack`, `density`, `thickness`, `minBone`, `limitMargin`, `friction`, `jointFriction`, `followRoot`, `totalMass`, `powered`, `strength`, `simulate`, `hitReactions`, `hitTime`
- **Director** (`DirectorComponent`): `timeline`, `playOnStart`, `loop`, `speed`, `bindings`, `skippable`, `skipAction`, `holdLast`
- **Interactable** (`InteractableComponent`): `prompt`, `action`, `range`, `hold`, `needLook`, `enabled`, `offset`, `needs`, `consume`, `cooldown`, `uses`
- **Health** (`HealthComponent`): `max`, `current`, `regen`, `regenDelay`, `armour`, `resist`, `zones`, `invulnTime`, `invulnerable`, `dead`, `respawnTime`, `destroyAfter`, `knockbackScale`, `fallDamage`, `fallSpeed`, `hurtSound`, `deathSound`, `numbers`
- **Inventory** (`InventoryComponent`): `size`, `maxWeight`, `autoPickup`, `pickupRadius`, `title`
- **Equipment** (`EquipmentComponent`): `slotNames`
- **ItemPickup** (`ItemPickupComponent`): `item`, `count`, `wear`, `autoPickup`, `despawn`
- **CraftingStation** (`CraftingStationComponent`): `station`, `range`
- **Stats** (`StatsComponent`): `base`
- **WaterVolume** (`WaterVolumeComponent`): `size`, `global`, `density`, `flow`, `drag`, `affectCharacters`, `outline`, `color`
- **Perception** (`PerceptionComponent`): `sight`, `fov`, `hearing`, `memory`, `eyeHeight`, `faction`, `hostileTo`, `hostileTags`, `tickRate`
- **Brain** (`BrainComponent`): `tree`, `enabled`, `tickRate`, `debug`, `navAgent`, `status`, `node`
- **SoftBody** (`SoftBodyComponent`): `kind`, `size`, `resolution`, `mass`, `compliance`, `shearCompliance`, `bendCompliance`, `pressure`, `iterations`, `damping`, `friction`, `thickness`, `gravityScale`, `drag`, `lift`, `windScale`, `pin`, `pins`, `attachTo`, `twoWay`, `model`, `color`, `texture`, `roughness`, `castShadows`
- **VehicleDamage** (`VehicleDamageComponent`): `mode`, `enabled`, `stiffness`, `deformScale`, `minImpact`, `spread`, `wrinkle`, `updateCollision`, `partsDamage`, `simulate`, `heatmap`, `lights`, `paint`, `beamRes`, `beamYield`, `beamBreak`, `shellMass`, `coupling`, `maxDent`, `energy`, `impacts`
- **VehiclePart** (`VehiclePartComponent`): `slot`, `kind`, `item`, `condition`, `level`, `capacity`, `temperature`, `running`, `size`, `wheel`, `bend`, `attached`
- **Plant** (`PlantComponent`): `species`, `castShadows`, `collide`, `wind`
- **Creature** (`CreatureComponent`): `species`, `plan`, `temperament`, `herd`, `leader`, `home`, `homeRadius`, `medium`, `tamed`, `owner`, `spawnKey`, `state`
- **Fauna** (`FaunaComponent`): `enabled`, `seed`, `species`, `density`, `cellSize`, `spawnRadius`, `despawnRadius`, `maxCreatures`, `flyers`, `swimmers`, `dayNight`, `inEditor`, `regrowMinutes`, `maxKilled`, `alive`, `cells`, `spawnMs`
- **Streamed** (`StreamedComponent`): (no fields)
- **StreamAnchor** (`StreamAnchorComponent`): `radius`, `colliders`

