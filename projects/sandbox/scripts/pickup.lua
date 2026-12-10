-- Pickup: a trigger (RigidBody with isSensor on) that bobs and spins. When a player touches it (or any body, with
-- anyBody on) it plays a sound where it was, tells everyone (event "pickup": who, value) and disappears.
local Pickup = {
  props = { sound = "synth:pickup_chime", value = 1, anyBody = false, spin = 120, bob = 0.15 },
}

function Pickup:start()
  self.base = self.entity.position
  self.t = 0
end

function Pickup:update(dt)
  self.t += dt
  self.entity:rotate(vec3(0, 1, 0), self.props.spin * dt)
  self.entity.position = self.base + vec3(0, math.sin(self.t * 3) * self.props.bob, 0)
end

function Pickup:contact(ev)
  if ev.kind ~= "TriggerEnter" or self.taken or not ev.other then return end
  local b = ev.other.behaviour
  if not self.props.anyBody and b ~= "Character" and b ~= "Player" then return end
  self.taken = true
  audio.play(self.props.sound, { position = self.entity.worldPosition })
  events.emit("pickup", ev.other, self.props.value)
  self.entity:destroy()
end

return Pickup
