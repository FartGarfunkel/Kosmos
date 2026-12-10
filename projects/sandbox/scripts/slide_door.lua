-- SlideDoor (tweens): slides along its own X axis when opened, with an easing curve; its light (if it has one)
-- brightens while it is open. Put it on a box with a kinematic RigidBody; open()/close() from a TriggerZone
-- (onEnter = "open", onExit = "close"), `other:send("open")` or the console: script.send <door> open.
-- openOnStart = true slides it open as play starts (a demo).
local SlideDoor = {
  props = {
    distance = 1.8, seconds = 1.2, ease = "inOutQuad", openOnStart = false, autoClose = 0,
    closedPos = vec3(0, 0, 0), closedSet = false,
  },
}

function SlideDoor:start()
  if not self.props.closedSet then
    self.props.closedPos = self.entity.position
    self.props.closedSet = true
  end
  self.entity.position = self.props.closedPos
  self.isOpen = false
  if self.props.openOnStart then self:open() end
end

function SlideDoor:open()
  if self.isOpen then return false end
  self.isOpen = true
  local target = self.props.closedPos + self.entity.rotation * vec3(self.props.distance, 0, 0)
  tween.to(self.entity, "position", target, self.props.seconds, self.props.ease, {
    onComplete = function()
      events.emit("doorOpened", self.entity)
      if self.props.autoClose > 0 then timer.after(self.props.autoClose, function() self:close() end) end
    end,
  })
  if self.entity:has("Light") then tween.to(self.entity, "Light.intensity", 8, self.props.seconds, "outSine") end
  return true
end

function SlideDoor:close()
  if not self.isOpen then return false end
  self.isOpen = false
  tween.to(self.entity, "position", self.props.closedPos, self.props.seconds, self.props.ease, {
    onComplete = function() events.emit("doorClosed", self.entity) end,
  })
  if self.entity:has("Light") then tween.to(self.entity, "Light.intensity", 1, self.props.seconds, "inSine") end
  return true
end

return SlideDoor
