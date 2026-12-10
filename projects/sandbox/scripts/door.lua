-- Door: swings on its hinge Joint (motor in position mode). Call open()/close() from anything, e.g. a TriggerZone,
-- `other:send("open")` or the console: script.send Door open. Whether it is open is saved with the scene.
local Door = {
  props = {
    open = false, openAngle = 95, torque = 3000, sounds = true,
    closed = quat.identity, closedSet = false, -- its closed rotation (a hinge's zero is the pose the joint is made in)
  },
}

local function swing(self)
  local target = if self.props.open then self.props.openAngle else 0
  self.entity:motor("position", target, self.props.torque)
end

function Door:start()
  if self.props.closedSet then
    self.entity.rotation = self.props.closed -- back to closed before the joint is made; the motor swings it open
  else
    self.props.closed = self.entity.rotation
    self.props.closedSet = true
  end
  swing(self) -- a door saved open starts open
end

function Door:open(by)
  if self.props.open then return false end
  self.props.open = true
  swing(self)
  if self.props.sounds then self.entity:play("synth:door_open") end
  events.emit("doorOpened", self.entity, by)
  return true
end

function Door:close()
  if not self.props.open then return false end
  self.props.open = false
  swing(self)
  if self.props.sounds then self.entity:play("synth:door_close") end
  events.emit("doorClosed", self.entity)
  return true
end

function Door:angle(): number
  return self.entity:jointValue()
end

return Door
