-- util: small helpers shared by scripts (require("util")). Editing it hot-reloads every script that requires it.
local util = {}

-- the point `step` metres from `from` toward `to` (or `to` itself when closer); also returns whether it arrived
function util.moveTowards(from: vector, to: vector, step: number): (vector, boolean)
  local d = to - from
  local len = d:length()
  if len <= step or len < 1e-9 then return to, true end
  return from + d * (step / len), false
end

-- an angle (degrees) wrapped into -180..180
function util.wrapAngle(a: number): number
  return (a + 180) % 360 - 180
end

return util
