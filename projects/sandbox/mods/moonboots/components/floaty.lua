-- Floaty: a mod's Luau component (Add component > Mod: Moon boots): floats its entity up and down and turns it.
local Floaty = {
  component = "Floaty",
  help = "Floats its entity up and down and turns it (Moon boots mod)",
  props = { height = 0.4, speed = 0.5, spin = 45 },
  propInfo = { height = { min = 0, max = 3, tip = "metres" }, speed = { min = 0, max = 4, tip = "cycles per second" },
               spin = { min = -360, max = 360, tip = "degrees per second" } },
}

function Floaty:start()
  self.base = self.entity.position
  self.t = 0
end

function Floaty:update(dt)
  self.t += dt
  self.entity.position = self.base + vec3(0, math.sin(self.t * self.props.speed * 2 * math.pi) * self.props.height, 0)
  self.entity:rotate(vec3(0, 1, 0), self.props.spin * dt)
end

return Floaty
