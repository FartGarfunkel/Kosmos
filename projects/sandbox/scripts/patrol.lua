-- Patrol: moves its entity through waypoints (offsets from where it started) and back again at a steady speed,
-- pausing at each one. Give it a kinematic RigidBody and it carries and pushes things (a moving platform).
-- Where it is on its round is in props, so a saved game resumes the patrol where it was.
local util = require("util")

local Patrol = {
  props = {
    points = { vec3(0, 0, 0), vec3(6, 0, 0), vec3(6, 0, 6) },
    speed = 2,       -- metres per second
    pause = 0.5,     -- seconds at each waypoint
    leg = 1,         -- heading for points[leg + 1]
    dir = 1,         -- 1 forwards, -1 back
    home = vec3(0, 0, 0), -- where it started (set once; a vec3 default keeps saved values vec3s)
    homeSet = false,
  },
  -- how the inspector shows the settings (optional: without it the types come from the defaults above)
  propInfo = {
    points = { tip = "waypoints, as offsets from where it started" },
    speed = { min = 0, max = 20, tip = "metres per second" },
    pause = { min = 0, max = 10, tip = "seconds it waits at each waypoint" },
    leg = { group = "State (kept in saves)", tip = "the waypoint it heads for next" },
    dir = { group = "State (kept in saves)", tip = "1 forwards, -1 back" },
    home = { group = "State (kept in saves)", tip = "where it started" },
    homeSet = { group = "State (kept in saves)" },
  },
}

function Patrol:start()
  if not self.props.homeSet then
    self.props.home = self.entity.position
    self.props.homeSet = true
  end
  self.waiting = 0
end

function Patrol:update(dt)
  local p = self.props
  local n = #p.points
  if n < 2 then return end
  if self.waiting > 0 then
    self.waiting -= dt
    return
  end
  local nextIndex = math.clamp(p.leg + p.dir, 1, n)
  local target = p.home + p.points[nextIndex]
  local pos, arrived = util.moveTowards(self.entity.position, target, p.speed * dt)
  self.entity.position = pos
  if arrived then
    p.leg = nextIndex
    if p.leg == n or p.leg == 1 then p.dir = -p.dir end
    self.waiting = p.pause
  end
end

return Patrol
