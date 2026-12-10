-- Spinner: turns its entity round an axis at a steady speed (degrees per second).
local Spinner = {
  props = { speed = 90, axis = vec3(0, 1, 0) },
  propInfo = { speed = { min = -720, max = 720, tip = "degrees per second (negative: the other way)" }, axis = { tip = "the axis it turns round" } },
}

function Spinner:update(dt)
  self.entity:rotate(self.props.axis, self.props.speed * dt)
end

return Spinner
