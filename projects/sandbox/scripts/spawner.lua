-- Spawner: every `interval` seconds it drops a new physics box (or the prefab named in `prefab`) just above itself,
-- and keeps at most `max` of them, removing the oldest. Uses a repeating timer.
local Spawner = {
  props = { interval = 1.5, max = 8, prefab = "", size = 0.25, height = 2, spawned = 0 },
}

function Spawner:start()
  self.alive = {}
  self.timer = timer.every(self.props.interval, function()
    self:spawn()
  end)
end

function Spawner:spawn()
  local p = self.props
  local at = self.entity.worldPosition + vec3(math.random() - 0.5, p.height, math.random() - 0.5)
  local e
  if p.prefab ~= "" then
    e = scene.spawn(p.prefab)
  else
    e = scene.create("Box " .. tostring(p.spawned + 1))
    local s = p.size
    e:add("RigidBody", { size = vec3(s, s, s), color = vec3(math.random(), 0.4, 1 - math.random() * 0.5) })
  end
  e.worldPosition = at
  e.rotation = quat.euler(math.random() * 360, math.random() * 360, 0)
  p.spawned += 1
  table.insert(self.alive, e)
  while #self.alive > p.max do
    local old = table.remove(self.alive, 1)
    if old:isValid() then old:destroy() end
  end
end

function Spawner:stop()
  timer.cancel(self.timer)
end

return Spawner
