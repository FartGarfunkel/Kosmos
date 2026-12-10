-- Moon boots: the example mod's autoload (it runs while the game plays, in the mod sandbox: files.* sees only this
-- mod's folder and its save data, no engine commands, no network).
local Mod = {}

local function equip(player)
  if not player or not player:has("Inventory") or items.count(player, "moon_boots") > 0 then return false end
  items.give(player, "moon_boots", 1)
  stats.mod(player, "speed", "pct", 0.4, nil, "moonboots")
  return true
end

function Mod:start()
  -- the banner: this mod's own UI document
  local banner = scene.create("Moon boots banner")
  banner:add("UIDocument", { path = "mods/moonboots/ui/banner.rml", order = 5 })
  -- a moon crystal floating where the game starts (a light with the mod's Floaty component)
  local p = scene.player()
  local at = p and (p.worldPosition + p.forward * 4 + vec3(0, 1.5, 0)) or vec3(0, 2, 0)
  local crystal = scene.create("Moon crystal", at)
  crystal:add("Light", { type = "Point", color = vec3(0.6, 0.85, 1), intensity = 8, range = 6 })
  crystal:add("Floaty", { height = 0.5, spin = 90 })
  if not equip(p) then   -- (the player may get its kit a moment after the world starts)
    timer.after(1, function() equip(scene.player()) end)
  end
  events.on("playerSpawned", function(e) equip(e) end)
  -- its save data: how many times it has been switched on (files.* inside the mod: save/ is writable)
  local n = tonumber(files.read("save/starts.txt") or "0") or 0
  files.write("save/starts.txt", tostring(n + 1))
  print("Moon boots is on (start " .. (n + 1) .. ")")
end

return Mod
