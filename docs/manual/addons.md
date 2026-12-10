# Add-ons

An add-on is a folder of scripts, components, editor tools and assets that you can share between projects and switch
on or off per project. Copy a folder into your project's `addons/` and enable it.

## Make one

Open **View > Add-ons**, type a name and click **New add-on** (or `kctl addon.new my-addon`). That makes
`addons/my-addon/` with a working example:

```
addons/my-addon/
  addon.json              name, version, author, description, "autoload": [...]
  components/my-addon.lua a Luau component (MyAddon: moves its entity up and down)
  scripts/my-addon_spin.lua  a behaviour (Script > Behaviour)
  tools/my-addon_tool.lua    an editor tool (Tools > Scripts)
  assets/                 models, textures, sounds, prefabs
```

Tick the box next to it in the Add-ons panel to enable it for this project. The project's `project.json` remembers
it (`"addons": ["my-addon"]`).

## What each folder does

- **components/**: each `.lua` file declares a component type. It shows in **Add component** under *Add-on: name*,
  and works like a built-in one: the Inspector edits its fields, scenes and prefabs save them, Ctrl+Z undoes them,
  and scripts read them (`e:get("MyAddon.height")`). While playing, each one runs on its entity like a script:
  `self.entity` is the entity, and `self.props` holds the fields. What the script changes shows in the Inspector, and
  what you change in the Inspector reaches the script.

  ```lua
  local Health = {
    component = "Health",                 -- the type's name (default: from the file name)
    help = "Hit points that come back over time",
    props = { hp = 100, regen = 1.5, tint = vec3(1, 0.2, 0.2) },
    propInfo = { hp = { min = 0, max = 500 }, tint = { type = "color" } },
  }
  function Health:update(dt) self.props.hp = math.min(100, self.props.hp + self.props.regen * dt) end
  return Health
  ```
  Fields can be numbers (`type = "int"` for whole numbers), booleans, strings (`type = "asset:model"` for a file
  picker) and vectors (`type = "color"` for a colour). `min`/`max` make a slider, `tip` a tooltip, and `group` a
  section. Saving the file updates the type: new fields appear, and existing values are kept by name.
- **scripts/**: behaviours, listed in the Script component's **Behaviour** list.
- **tools/**: editor tool scripts, in **Tools > Scripts**.
- **autoload/**: scripts that run once per game while playing, like the project's own autoloads. The manifest's
  `"autoload"` list can name more.
- **assets/**: everything here shows in the Assets panel and the file pickers.

## Switching one off

Untick it. Its scripts, components, tools and autoloads stop running, and its components leave the Add component
menu. Entities keep their add-on components and values, and scenes still save them, so switching it back on brings
everything back.

## Commands

`addon.list`, `addon.info <id>`, `addon.enable <id> [off]`, `addon.new <id>`, `addon.components` (the Luau component
types, their fields and errors).
