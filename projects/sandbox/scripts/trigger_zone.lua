-- TriggerZone: goes on a sensor (RigidBody with isSensor on). When the first body enters it calls `onEnter` on the
-- target entity's script (default: Door:open), when the last one leaves it calls `onExit` (Door:close).
local Zone = {
  props = { target = "Door", onEnter = "open", onExit = "close", playersOnly = false },
}

local function counts(self, other): boolean
  if not other then return false end
  if not self.props.playersOnly then return true end
  local b = other.behaviour
  return b == "Character" or b == "Player"
end

function Zone:start()
  self.inside = 0
end

function Zone:fire(method: string, other)
  local target = scene.find(self.props.target)
  if target and method ~= "" then
    target:send(method, other)
  end
end

function Zone:contact(ev)
  if not counts(self, ev.other) then return end
  if ev.kind == "TriggerEnter" then
    self.inside += 1
    if self.inside == 1 then self:fire(self.props.onEnter, ev.other) end
  elseif ev.kind == "TriggerExit" then
    self.inside = math.max(0, self.inside - 1)
    if self.inside == 0 then self:fire(self.props.onExit, ev.other) end
  end
end

return Zone
