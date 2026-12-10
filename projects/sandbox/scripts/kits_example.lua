-- kits_example.lua: the gameplay kits from Luau. Attach it to any entity (script.attach <entity> scripts/kits_example.lua).
--  - kit events arrive as methods (hurt, died, interact, pickup, ...) and as events.on listeners
--  - a custom behaviour-tree node: <Taunt text="..."/> usable in any Brain's XML (ai/*.xml)
--  - items, stats, dice and health calls
local Example = { props = { taunts = 0 } }

-- a behaviour-tree action written in Luau: ports arrive as strings; return "running", "success" or "failure"
ai.action("Taunt", function(entity, ports, first, dt)
  kit.floatText(entity.worldPosition + vec3(0, 2.2, 0), ports.text or "Come here!", vec3(1, 0.6, 0.4), 1.5)
  return "success"
end, { "text" })

-- a condition: true while the entity carries any coin
ai.condition("HasCoins", function(entity, ports)
  return items.count(entity, "coin") > 0
end)

function Example:start()
  self.listener = events.on("died", function(who, killer, args)
    if killer and scene.player() and killer.id == scene.player().id then
      print(who.name .. " was defeated by the player (" .. tostring(args.type) .. ")")
      items.give(killer, "coin", 3)
    end
  end)
  local total, rolls, text = dice.roll("2d6+3")
  print("dice: " .. text)
end

function Example:hurt(attacker, args)
  print(self.entity.name .. " took " .. string.format("%.1f", args.amount) .. " " .. args.type .. " damage")
end

function Example:interact(user, args)
  -- a gift once, then a regeneration effect
  if items.count(user, "medkit") == 0 then
    items.give(user, "medkit", 1)
  else
    stats.effect(user, "regen", 6)
  end
end

return Example
