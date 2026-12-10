-- kit_door.lua: a locked door for the interaction kit. Its Interactable needs the item "key" and a 1 s hold;
-- interacting calls this script's interact(user, args) (every kit event reaches a script method of the same name).
-- Unlocked, it slides up out of the way and the prompt goes; whether it is open is saved with the game (props).
local Door = { props = { open = false, lift = 2.4 } }

function Door:start()
  if self.props.open then self:raise() end
end

function Door:raise()
  self.entity:translate(vec3(0, self.props.lift, 0))
  self.entity:set("Interactable.enabled", false)
end

function Door:interact(user, args)
  if self.props.open then return end
  self.props.open = true
  self:raise()
  self.entity:play("synth:door_open")
  kit.floatText(self.entity.worldPosition + vec3(0, 1.5, 0), "Unlocked", vec3(1, 0.85, 0.4), 2)
  print(user.name .. " opened " .. self.entity.name)
end

return Door
