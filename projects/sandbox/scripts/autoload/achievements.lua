-- Sandbox demo of the store (engine/store.h; data/achievements.json; docs/manual/achievements-and-stores.md):
-- "first_steps" unlocks once player 1 has walked 5 m, every jump counts towards "jumper" (the stat "jumps").
local Demo = {}

function Demo:start()
	self.home = nil
end

function Demo:update(dt)
	local p = scene.player(1)
	if p and not store.unlocked("first_steps") then
		if not self.home then
			self.home = p.worldPosition
		elseif p.worldPosition:distance(self.home) > 5 then
			store.unlock("first_steps")
		end
	end
	if input.pressed("jump") then
		store.addStat("jumps", 1)
	end
end

return Demo
