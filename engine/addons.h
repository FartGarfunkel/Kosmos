// addons.h: project add-ons (addons.cpp; MUST #23). An add-on is a folder addons/<id>/ in the project with a manifest,
// addon.json ({"name", "version", "author", "description", "autoload": [...]}), and any of:
//   scripts/     Luau behaviours: listed under Script > Behaviour ("lua:addons/<id>/scripts/x.lua")
//   components/  Luau components: each file declares a component type (its props are the fields) that the Inspector's
//                Add Component offers; it runs like a script on its entity while playing (script_components.cpp)
//   tools/       editor tool scripts (Tools > Scripts)
//   autoload/    autoload scripts while playing (and the files the manifest's "autoload" lists)
//   assets/      models, textures, sounds, prefabs... (the Assets panel and the pickers)
// Enabling is per project (project.json "addons": ["id", ...]); an add-on is off until enabled (the Add-ons panel,
// addon.enable). A disabled one's scripts, tools, autoloads and components do not run, and its components are not
// offered, but scenes keep their data (its component types stay known). Commands: addon.list, addon.enable <id> [off],
// addon.new <id>, addon.info <id>.
#pragma once
#include "core.h"

namespace kosmos::addons {

struct Addon {
  std::string id;              // the folder's name
  std::string dir;             // absolute
  std::string rel;             // "addons/<id>"
  std::string name, version, author, description;
  std::string error;           // a manifest that does not read
  bool enabled = false;
  std::vector<std::string> scripts, components, tools, autoloads, assets;   // project-relative files
};
const std::vector<Addon>& list();                       // the project's add-ons (rescanned when files change)
const Addon* find(const std::string& id);
bool enabled(const std::string& id);
bool allowed(const std::string& projectRelPath);        // false for a file inside a disabled add-on
std::vector<std::string> enabledFiles(const char* kind);   // "scripts" "components" "tools" "autoload" "assets"
std::vector<std::string> allFiles(const char* kind);    // every add-on's, enabled or not
bool setEnabled(const std::string& id, bool on, std::string* err = nullptr);
bool create(const std::string& id, std::string& err);   // a new add-on from the template (a component, a script, a tool)
u64 version();                                          // bumps whenever the list or an enabled state changes
void registerAddons();                                  // panel, commands, the folder watcher

}  // namespace kosmos::addons
