-- kosmos.d.luau: the Kosmos scripting API as Luau type definitions (luau-lsp's definitions format).
-- The engine's own type checker (script.check, engine/script_types.cpp) reads this file plus the generated part
-- (every component type with its reflected fields); `script.defs` writes both into <project>/types/kosmos.d.luau and
-- points luau-lsp at it (.luaurc, .vscode/settings.json), so editors complete and check against the same API.
-- Keep in step with engine/script.h (the API reference), script_api.cpp, script_libs.cpp, kit_lua.cpp.

declare extern type vec3 with
	x: number
	y: number
	z: number
	function length(self): number
	function normalized(self): vec3
	function dot(self, other: vec3): number
	function cross(self, other: vec3): vec3
	function distance(self, other: vec3): number
	function lerp(self, other: vec3, t: number): vec3
	function __add(self, other: vec3): vec3
	function __sub(self, other: vec3): vec3
	function __mul(self, other: vec3 | number): vec3
	function __div(self, other: vec3 | number): vec3
	function __unm(self): vec3
end

declare extern type quat with
	w: number
	x: number
	y: number
	z: number
	forward: vec3
	right: vec3
	up: vec3
	function inverse(self): quat
	function slerp(self, other: quat, t: number): quat
	function euler(self): vec3
	function __mul(self, other: quat): quat
	function __mul(self, other: vec3): vec3
end

declare extern type Component with
	entity: Entity
	type: string
	fields: { string }
end

declare extern type Entity with
	id: number
	-- tags (parity1's; declared by parity2)
	tags: { string }
	function hasTag(self, tag: string): boolean
	function addTag(self, tag: string): boolean
	function removeTag(self, tag: string): boolean
	name: string
	enabled: boolean
	parent: Entity?
	children: { Entity }
	position: vec3
	rotation: quat
	scale: vec3
	worldPosition: vec3
	worldRotation: quat
	framePosition: vec3
	forward: vec3
	right: vec3
	up: vec3
	velocity: vec3
	angularVelocity: vec3
	mass: number
	grounded: boolean
	script: string?
	behaviour: string?
	props: { [string]: any }
	components: { string }
	valid: boolean
	function get(self, what: string): any
	function set(self, what: string, value: any): ()
	function has(self, componentType: string): boolean
	--@component-overloads
	function add(self, componentType: string, fields: { [string]: any }?): Component
	function remove(self, componentType: string): ()
	function component(self, componentType: string): Component?
	function destroy(self): ()
	function find(self, name: string): Entity?
	function child(self, index: number): Entity?
	function setParent(self, parent: Entity?, keepWorld: boolean?): ()
	function impulse(self, v: vec3): ()
	function force(self, v: vec3): ()
	function drive(self, throttle: number, steer: number, brake: number?, handbrake: number?): ()
	function vehicle(self): { [string]: any }?
	function motor(self, mode: "off" | "velocity" | "position", target: number?, maxForce: number?): ()
	function jointValue(self): number
	function send(self, method: string, ...: any): any
	function play(self, clip: string, opts: AudioOptions?): number
	function lookAt(self, target: vec3 | Entity, up: vec3?): ()
	function translate(self, v: vec3, ownAxes: boolean?): ()
	function rotate(self, axis: vec3, degrees: number, world: boolean?): ()
	function toWorld(self, p: vec3): vec3
	function toLocal(self, p: vec3): vec3
	function distance(self, to: vec3 | Entity): number
	function isValid(self): boolean
end

export type AudioOptions = {
	volume: number?, pitch: number?, bus: string?, loop: boolean?, position: vec3?, entity: Entity?, spatial: boolean?,
	minDistance: number?, maxDistance: number?, rolloff: number?, reverb: number?, delay: number?, fadeIn: number?,
	occlude: boolean?, fx: { any }?,
}
export type ContactEvent = {
	kind: "Begin" | "End" | "Hit" | "TriggerEnter" | "TriggerExit" | "JointBreak",
	other: Entity?, point: vec3, normal: vec3, speed: number, impulse: number,
}
export type RayHit = { entity: Entity?, point: vec3, normal: vec3, distance: number }
-- ignore: an entity or a list (each with its character capsule and its children); ignoreSelf: the calling script's entity
export type QueryOptions = { ignore: (Entity | { Entity })?, ignoreSelf: boolean?, layers: { string }?, sensors: boolean? }
-- a script's instance (`self` in its callbacks): function Door:start() ... end; annotate with (self: Script) in strict files
export type Script = { entity: Entity, props: { [string]: any } }

declare function vec3(x: number?, y: number?, z: number?): vec3
declare quat: {
	identity: quat,
	new: (w: number, x: number, y: number, z: number) -> quat,
	euler: ((x: number, y: number?, z: number?) -> quat) & ((degrees: vec3) -> quat),
	axisAngle: (axis: vec3, degrees: number) -> quat,
	lookAt: (forward: vec3, up: vec3?) -> quat,
	fromTo: (a: vec3, b: vec3) -> quat,
}

declare scene: {
	time: number, name: string, path: string, playing: boolean,
	find: (name: string) -> Entity?,
	get: (idOrName: number | string) -> Entity?,
	create: (name: string, localPos: vec3?, parent: Entity?) -> Entity,
	spawn: (prefabOrModel: string, localPos: vec3?, parent: Entity?, rot: quat?) -> Entity?,
	destroy: (e: Entity) -> (),
	all: (componentType: string?) -> { Entity },
	raycast: (origin: vec3, dir: vec3, max: number?) -> RayHit?,
	player: (index: number?) -> Entity?,
	selected: () -> Entity?,
	frame: () -> Entity?,
	tagged: (tag: string) -> { Entity },
}

declare input: {
	value: (action: string, player: number?) -> number,
	down: (action: string, player: number?) -> boolean,
	pressed: (action: string, player: number?) -> boolean,
	axis: (negative: string, positive: string, player: number?) -> number,
	key: (name: string) -> boolean,
	keyPressed: (name: string) -> boolean,
	mouse: (button: string?) -> boolean,
	mousePressed: (button: string?) -> boolean,
	mouseDelta: () -> (number, number),
	enabled: (player: number?) -> boolean,
}

declare physics: {
	raycast: (origin: vec3, dir: vec3, max: number?, opts: QueryOptions?) -> RayHit?,
	raycastAll: (origin: vec3, dir: vec3, max: number?, opts: QueryOptions?) -> { RayHit },
	sphereCast: (origin: vec3, radius: number, dir: vec3, max: number?, opts: QueryOptions?) -> RayHit?,
	overlapSphere: (centre: vec3, radius: number, opts: QueryOptions?) -> { Entity },
	overlapBox: (centre: vec3, half: vec3, rot: quat?, opts: QueryOptions?) -> { Entity },
	gravity: (at: vec3?) -> vec3,
	setLayersCollide: (a: string, b: string, on: boolean) -> (),
	impulse: (e: Entity, v: vec3) -> (),
}

declare audio: {
	play: (clip: string, opts: AudioOptions?) -> number,
	stop: (handle: number, fade: number?) -> (),
	stopAll: () -> (),
	playing: (handle: number) -> boolean,
	volume: (handle: number, v: number) -> (),
	pitch: (handle: number, p: number) -> (),
	music: (mood: string?, fade: number?, seed: number?, when: ("now" | "beat" | "bar" | "end")?) -> (),
	intensity: (level: number?) -> number,
	stinger: (name: string, when: ("beat" | "bar" | "now")?) -> (),
	bed: (preset: string, level: number?) -> (),
	ui: (clip: string, volume: number?) -> number,
	say: (text: string, entity: Entity?, speaker: string?) -> number,
	line: (clip: string, caption: string, speaker: string?, entity: Entity?) -> number,
	creature: (entity: Entity, species: string, kind: string?, size: number?) -> number,
	fx: (bus: string, fxType: string, params: { [string]: number }?) -> number,
	fxSet: (bus: string, slot: number, param: string, value: number) -> (),
	fxClear: (bus: string) -> (),
	env: () -> { estimate: number, zone: string, enclosure: number, sky: number, walls: number, underwater: boolean },
}

export type TerrainOptions = { shape: string?, strength: number?, material: number? }
declare terrain: {
	dig: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number,
	add: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number,
	flatten: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number,
	paint: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number,
	smooth: (pos: vec3, radius: number, material: number?, opts: TerrainOptions?) -> number,
	ground: (pos: vec3) -> (vec3?, vec3?),
	density: (pos: vec3) -> number,
}

declare timer: {
	after: (seconds: number, fn: () -> ()) -> number,
	every: (seconds: number, fn: () -> ()) -> number,
	cancel: (id: number) -> (),
	now: () -> number,
}
declare events: {
	on: (name: string, fn: (...any) -> ()) -> number,
	off: (id: number) -> (),
	emit: (name: string, ...any) -> number,
}
declare function spawn(fn: (...any) -> (), ...: any): thread
declare function wait(seconds: number?): ()
declare function require(name: string): any
declare function run(command: string): any
declare function log(...: any): ()
declare function warn(...: any): ()

declare json: {
	encode: (value: any, pretty: boolean?) -> string,
	decode: (text: string) -> any,
}
declare files: {
	read: (projectPath: string) -> string?,
	write: (projectPath: string, text: string) -> boolean,
	exists: (projectPath: string) -> boolean,
	list: (projectDir: string) -> { string },
}
declare engine: {
	dt: number, time: number, frame: number, fps: number, playing: boolean, paused: boolean, mode: string, project: string,
	server: boolean,
}

-- autoload scripts (entity-less, project.json "autoload" or scripts/autoload/): another one's instance table
declare function autoload(name: string): { [string]: any }?

-- editor tool scripts (tools/*.lua): only while editing
declare editor: {
	selection: () -> { Entity },
	select: (entities: { Entity } | Entity | nil) -> (),
	toast: (text: string, kind: ("info" | "ok" | "warning" | "error")?) -> (),
	camera: () -> (vec3, quat),
	undo: (label: string, fn: () -> ()) -> (),
	editing: boolean,
}

-- gameplay kits (kit_lua.cpp)
export type HitInfo = { entity: Entity?, point: vec3, normal: vec3, distance: number, dealt: number? }
declare health: {
	damage: (e: Entity, amount: number, opts: { [string]: any }?) -> number,
	heal: (e: Entity, amount: number) -> number,
	kill: (e: Entity, source: Entity?) -> (),
	revive: (e: Entity, fraction: number?) -> (),
	get: (e: Entity) -> { current: number, max: number, dead: boolean, armour: number },
	explode: (pos: vec3, opts: { [string]: any }?) -> number,
	hitscan: (origin: vec3, dir: vec3, max: number?, ignore: Entity?) -> HitInfo?,
}
-- an item definition (data/items/*.json): model = what it looks like (a glTF or prefab path, "" = a coloured box)
export type ItemDef = { id: string, name: string, desc: string, stack: number, weight: number, tags: { string }, equip: string,
	stats: { [string]: any }, use: any, color: string, rarity: string, data: { [string]: any }, model: string, icon: string, file: string }
declare items: {
	give: (e: Entity, id: string, n: number?) -> number,
	take: (e: Entity, idOrTag: string, n: number?) -> number,
	count: (e: Entity, idOrTag: string) -> number,
	list: (e: Entity) -> { any },
	def: (id: string) -> ItemDef?,
	use: (e: Entity, slot: number) -> boolean,
	equip: (e: Entity, slot: number) -> boolean,
	unequip: (e: Entity, slotName: string) -> boolean,
	drop: (e: Entity, slot: number, n: number?) -> Entity?,
	spawn: (id: string, n: number, pos: vec3) -> Entity?,
	move: (from: Entity, i: number, to: Entity, j: number, n: number?) -> boolean,
	craft: (e: Entity, recipe: string, times: number?) -> (boolean, string?),
	canCraft: (e: Entity, recipe: string) -> (boolean, { [string]: number }?),
	recipes: (station: string?) -> { any },
	open: (container: Entity, player: number?) -> (),
}
declare stats: {
	get: (e: Entity, stat: string, default: number?) -> number,
	base: (e: Entity, stat: string, value: number) -> (),
	mod: (e: Entity, stat: string, op: "add" | "pct" | "set", value: number, seconds: number?, source: string?) -> (),
	unmod: (e: Entity, source: string) -> (),
	explain: (e: Entity, stat: string) -> string,
	effect: (e: Entity, id: string, seconds: number?, level: number?, source: string?) -> (),
	clear: (e: Entity, id: string?) -> (),
	effectTime: (e: Entity, id: string) -> number,
}
declare dice: {
	roll: (expr: string, stream: string?) -> (number, { number }, string),
	d20: (modifier: number?, advantage: number?) -> number,
	seed: (n: number?) -> (),
}
declare ai: {
	action: (name: string, fn: (entity: Entity, ports: { [string]: any }, first: boolean, dt: number) -> any, ports: { string }?) -> (),
	condition: (name: string, fn: (entity: Entity, ports: { [string]: any }) -> boolean, ports: { string }?) -> (),
	get: (e: Entity, key: string) -> any,
	set: (e: Entity, key: string, value: any) -> (),
	target: (e: Entity) -> Entity?,
	noise: (pos: vec3, radius: number, source: Entity?, kind: string?) -> (),
	canSee: (a: Entity, b: Entity) -> boolean,
	hostile: (a: Entity, b: Entity) -> boolean,
	faction: (e: Entity) -> string,
}
declare water: {
	at: (pos: vec3) -> { inWater: boolean, depth: number, surface: number, up: vec3, flow: vec3, density: number, volume: Entity? },
}
-- timelines (engine/timeline.h): a Director entity's cutscene; events.on("timeline", function(director, name, data, time))
declare timeline: {
	play: (director: Entity | number, from: number?) -> boolean,
	stop: (director: Entity | number) -> boolean,
	skip: (director: Entity | number) -> boolean,
	seek: (director: Entity | number, t: number) -> boolean,
	time: (director: Entity | number) -> number,
	playing: (director: Entity | number) -> boolean,
}
declare interact: {
	target: (player: number?) -> Entity?,
	use: (user: Entity, target: Entity) -> (boolean, string?),
}
declare kit: {
	send: (name: string, entity: Entity, other: Entity?, args: any?) -> (),
	floatText: (pos: vec3, text: string, colour: vec3?, seconds: number?) -> (),
}

-- store and platform services (parity2, store_lua.cpp): achievements, stats, leaderboards, cloud saves, presence, lobbies
export type Achievement = { id: string, name: string, description: string, icon: string, hidden: boolean, unlocked: boolean,
	unlockedAt: number, progress: number, goal: number }
export type ScoreList = { ok: boolean, board: string, error: string, entries: { { rank: number, score: number, user: string, me: boolean } } }
export type Lobby = { id: string, name: string, owner: string, members: number, max: number, locked: boolean, connect: string }
declare store: {
	unlock: (id: string) -> boolean,
	lock: (id: string) -> boolean,
	progress: (id: string, cur: number, max: number?) -> (),
	unlocked: (id: string) -> boolean,
	achievements: () -> { Achievement },
	stat: (name: string) -> number,
	setStat: (name: string, value: number) -> (),
	addStat: (name: string, delta: number?) -> (),
	stats: () -> { [string]: number },
	submitScore: (board: string, score: number, fn: ((ScoreList) -> ())?) -> (),
	scores: (board: string, opts: { range: ("global" | "around" | "friends")?, count: number? } | ((ScoreList) -> ()), fn: ((ScoreList) -> ())?) -> (),
	presence: (key: string, value: string?) -> (),
	user: () -> string,
	friends: () -> { { id: string, name: string, online: boolean, playing: boolean } },
	invite: (friendId: string?) -> boolean,
	connect: () -> string,
	lobbies: (fn: (ok: boolean, lobbies: { Lobby }, err: string) -> ()) -> (),
	createLobby: (opts: { max: number?, public: boolean? }?, fn: ((ok: boolean, lobby: Lobby, err: string) -> ())?) -> (),
	joinLobby: (id: string, fn: ((ok: boolean, lobby: Lobby, err: string) -> ())?) -> (),
	backend: () -> string,
	cloudSync: () -> { [string]: any },
}

-- parity1's libraries (tween.h, http.h, cursor.h); declared by parity2 so scripts using them type-check
export type HttpResponse = { status: number, ok: boolean, body: string, error: string, headers: { [string]: string },
	seconds: number, json: () -> (any, string?) }
declare tween: {
	to: (e: Entity, prop: string, value: any, seconds: number, ease: string?, opts: { [string]: any }?) -> number,
	from: (e: Entity, prop: string, startValue: any, seconds: number, ease: string?, opts: { [string]: any }?) -> number,
	sequence: (steps: { any }, opts: { [string]: any }?) -> number,
	cancel: (idOrEntity: number | Entity, prop: string?) -> number,
	active: (id: number) -> boolean,
	pause: (id: number, on: boolean?) -> (),
	ease: (name: string, t: number) -> number,
	count: () -> number,
}
declare http: {
	get: (url: string, fn: ((HttpResponse) -> ())?, opts: { [string]: any }?) -> number,
	post: (url: string, body: string | { [any]: any }, fn: ((HttpResponse) -> ())?, opts: { [string]: any }?) -> number,
	request: (req: { [string]: any }, fn: ((HttpResponse) -> ())?) -> number,
	pending: () -> number,
}
declare cursor: {
	set: (image: string?, hotX: number?, hotY: number?) -> boolean,
	define: (name: string, image: string, hotX: number?, hotY: number?) -> boolean,
}

-- dialogue and quests (kit_dialogue.cpp, kit_quest.cpp; declared by polishC for visual scripting)
declare dialogue: {
	start: (graph: string, player: Entity?, node: string?, speaker: Entity?) -> boolean,
	choose: (index: number, player: Entity?) -> boolean,
	flag: (player: Entity, name: string, value: any?) -> any,
	action: (name: string, fn: (...any) -> ()) -> (),
	condition: (name: string, fn: (...any) -> boolean) -> (),
}
declare quests: {
	start: (player: Entity, quest: string) -> boolean,
	progress: (player: Entity, quest: string, objective: string, amount: number?) -> boolean,
	advance: (player: Entity, quest: string) -> boolean,
	complete: (player: Entity, quest: string) -> boolean,
	fail: (player: Entity, quest: string) -> boolean,
	state: (player: Entity, quest: string) -> string,
	stage: (player: Entity, quest: string) -> number,
}
declare combat: {
	attack: (e: Entity) -> boolean,
	block: (e: Entity, on: boolean?) -> (),
	dodge: (e: Entity, direction: vec3?) -> boolean,
	stamina: (e: Entity) -> number,
}
declare weapons: {
	fire: (e: Entity, target: (Entity | vec3)?) -> boolean,
	reload: (e: Entity) -> boolean,
	mode: (e: Entity) -> string,
	state: (e: Entity) -> { [string]: any },
}

-- the game UI from scripts (vgraph_editor.cpp): data model values, documents, messages. player: 1-based, nil = everyone
-- a UI event (ui.on): event = the DOM event or the action word; id = the element (or its nearest ancestor with an id)
export type UiEvent = { doc: string, id: string, event: string, action: string, args: { string }, value: any, player: number? }
-- the game UI from scripts (lua_ui.cpp). player: 1-based, nil = everyone. doc: "ui/hud.rml", its file name, or "*"
declare ui: {
	-- set(path, value, player?) or set(doc, key, value): the key for the players who have that document open
	set: (path: string, value: any, player: any?) -> (),   -- (or set(doc, key, value))
	get: (path: string, player: (number | string)?) -> any,   -- get(path, player?) or get(doc, key)
	open: (document: string, player: number?) -> number,
	close: (document: string?, player: number?) -> (),
	toggle: (document: string, player: number?) -> (),
	isOpen: (document: string, player: number?) -> boolean,
	notify: (text: string, seconds: number?, player: number?) -> (),
	caption: (text: string, speaker: string?, seconds: number?, player: number?) -> (),
	-- event: a DOM event (click, focus, blur, change, submit, keydown, mouseover...) or an action word
	-- (onclick="buy sword" -> "buy"; "var:<root>" = a two-way binding changed). id "*": any element. -> handle
	on: (doc: string, id: string, event: string, fn: (ev: UiEvent) -> ()) -> number,
	off: (handle: number) -> (),
	emit: (action: string, ...any) -> (),
}
-- visual scripts' generated Luau calls this as their wires run (the editor's live highlighting; nothing in a game)
declare vgraph: {
	trace: (graph: number, wire: number) -> (),
}

