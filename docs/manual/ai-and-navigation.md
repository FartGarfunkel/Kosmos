# AI and navigation

Characters that walk round obstacles, follow the player, patrol, notice intruders, chase and run away.

## Walking about: NavAgent
**Create > Characters > NPC (wanders)** and **NPC (follows the player)** are ready-made. What makes them move is a
**NavAgent** component:
- *mode*: **Idle**, **MoveTo** (*target*, a point), **Follow** (*targetEntity*; none = player 1), **Wander** (round
  where it started, within *wanderRadius*, with a *pause* between walks), **Patrol** (the *patrol* points in turn).
- *speed*, *acceleration*, *avoidance* (how hard it steps round others), *arrivalDistance*.
- *size*: Human, Large or Vehicle. Big agents take wider ways round.

They walk on a **navigation mesh**: the walkable ground, worked out by the engine from the terrain, buildings and
static props near the agents, and redone when the land is dug or built on. Nothing to bake by hand.
- `nav.debug on` shows the mesh in the view; `nav.stats` gives the numbers.
- `nav.spawn 10` adds ten test walkers where you look, `nav.goto` sends them where you look, `nav.despawn` removes them.
- **NavLink** components let agents jump gaps, drop down ledges, or climb ladders.

## Seeing and hearing: Perception
**Perception** gives a character senses: *sight* (distance), *fov* (how wide it looks), *hearing*, *memory* (how
long it remembers what it saw). *faction* and *hostileTo* say who is an enemy (factions are in
`data/ai/factions.json`); *hostileTags* makes anything with those tags an enemy.

## Deciding: Brain and behaviour trees
A **Brain** runs a **behaviour tree**: a file that says what to do, top to bottom, every moment. The guard's tree
(`data/ai/guard.xml`, **Create > Characters > Guard (AI brain)**) reads like this:
1. badly hurt and an enemy about: shout "Help!" and run away;
2. an enemy seen: shout "Halt!", chase it, hit it when close;
3. otherwise: walk the patrol.

Copy a tree into your project's `ai/` folder and change it: the numbers (speeds, distances, damage), the lines it
says, or the order. The trees are BehaviorTree.CPP XML files, and the free Groot2 editor shows them as graphs.
Set *debug* on the Brain to see which branch runs. Other trees in `data/ai/` are for animals: herds, predators,
skittish and territorial creatures (`wander.xml` just wanders).

Scripts can make their own decisions too: read `self.entity`, set `NavAgent.mode` and `NavAgent.target` with
`self.entity:set("NavAgent.target", position)`.

## Grids and tiles
For board games, top-down and 2D games, C++ game code finds paths on any grid (A*, `navGridPath`) or over a 2D
tilemap's open cells (`navTilemapPath`).

See also: [Animation and timelines](animation-and-timelines.md) (agents animate from their speed),
[Make your first game: an RPG village](tutorial-rpg.md).
