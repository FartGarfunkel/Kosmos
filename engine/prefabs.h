// prefabs.h: live prefabs (prefab_live.cpp). A prefab instance in a scene is ordinary entities (scenes stay complete and
// readable without this system) whose root carries a PrefabLink: the file, which entity of the file each instance
// entity is, and the instance's overrides. Behaviour follows Unity's model and Godot's scene inheritance (ideas):
//  - Editing the prefab (Apply from an instance, or saving the file) updates every instance in the open scene; what an
//    instance changed (overrides) is kept: fields, name, transform below the root, added/removed components, added or
//    deleted child entities. The root's own position and rotation are the instance's placement, never synced.
//  - Overrides are what differs from the prefab. They are found when an edit closes its undo step and stored on the
//    instance root, so an instance keeps them when the prefab changes while the scene is closed.
//  - Nested prefabs: a prefab may hold instances of other prefabs (with their own overrides, at that level). Reading a
//    prefab resolves the ones inside it first, recursively, so a change to an inner prefab reaches every outer one.
//  - Variants: a prefab whose root is itself an instance of another prefab (its base) with its own overrides
//    (prefab.variant). Changing the base changes the variant where the variant did not override it.
//  - Inspector: overridden values are blue with a bar; right-click: revert to the prefab / apply to the prefab (the
//    outermost one, or the inner one for nested parts). The instance bar: Open, Apply all, Revert all, Unpack.
//  - Undo: syncs, applies and reverts are undo steps; an apply's prefab file write is undone with it.
// Commands: prefab.info, prefab.apply, prefab.revert, prefab.variant, prefab.sync, prefab.unpack (+ prefab.save/spawn).
#pragma once
#include "scene.h"

namespace kosmos::prefabs {

struct Where {                 // an entity's place in the outermost prefab instance that holds it
  u32 root = 0;                // the instance root (has the PrefabLink)
  int pid = -1;                // the entity's id in the prefab file (-1: added to the instance, not in the prefab)
  std::string path;            // the prefab file
};
bool where(const Scene& sc, u32 entity, Where& w);
json resolved(const std::string& path);                       // the prefab file with its nested instances brought up to date
u32 instantiate(Scene& sc, const std::string& path, u32 parent, dvec3 local);   // a linked instance (0: failed)
bool sync(Scene& sc, u32 root);                                // the instance takes the prefab's current state (not overrides)
int syncAll(Scene& sc, const std::string& path = "");          // every instance (of a file); returns how many changed
bool refreshOverrides(Scene& sc, u32 root);                    // overrides = what differs from the prefab now
std::vector<u32> noteEdits(Scene& sc, const std::vector<u32>& changed, const std::unordered_map<u32, json>& before);   // undo hook
std::vector<std::string> overridesOf(const Scene& sc, u32 entity);   // "pos", "Light.range", "+Light"...
bool isOverridden(const Scene& sc, u32 entity, const std::string& what);
bool revert(Scene& sc, u32 entity, const std::string& what);   // what: one path, "" the entity, "*" the whole instance
bool apply(Scene& sc, u32 entity, const std::string& what, bool inner = false);   // into the prefab file (inner: the nested one)
bool unpack(Scene& sc, u32 root);                              // plain entities again
bool makeVariant(const std::string& basePath, const std::string& name, std::string& outPath);
void linkAsInstance(Scene& sc, u32 root, const std::string& path);   // after "Save as prefab": the entities become its instance
void registerPrefabs();                                        // commands, the editor's file watcher
void inspectorBar(Scene& sc, u32 entity);                      // the Inspector's prefab bar (editor)
void fieldMenu(Scene& sc, u32 entity, const std::string& what);   // right-click on a value: revert / apply

}  // namespace kosmos::prefabs
