# Input actions

Games in Kosmos never ask "is the Space key down?". They ask "is **jump** pressed?". *jump* is an **action**, and
which keys, mouse buttons and gamepad buttons do it is a setting you (and your players) can change. That is how
every game gets full gamepad support and rebindable controls for free.

## The actions every game has
| Action | Keyboard / mouse | Gamepad |
|---|---|---|
| move_forward / back / left / right | W S A D, arrows | left stick |
| jump | Space | A |
| run | Left Shift | left stick click |
| crouch / crawl | Left Ctrl / C | right stick click / D-pad down |
| use / alt_use | left / right mouse | RT / LT |
| interact | E | X |
| toggle_view | V | Back |
| menu (pause) | Escape | Start |
| throttle / brake / steer (vehicles) | W S A D | RT LT, left stick |
| vehicle_toggle (get in/out) | F | Y |
| quick_save / quick_load | F5 / F9 (in a running game) | |

Gamepad buttons are positions: **A** is the bottom face button on every pad (Cross on PlayStation pads). The
on-screen prompts show each player the right picture for their own pad.

## Change the defaults: the Input panel
**View > Game > Input** lists every action. Click a slot and press the key, mouse button or pad button you want; **Esc**
cancels, **Backspace** clears the slot. A binding used by two actions shows in red. *Mode* says how the action
reacts: a normal press, a toggle (press once to hold, again to let go), a double tap, or a long press.
**Save to project** writes your project's `data/input.json` (it only needs what differs from the engine's defaults);
saving that file applies it at once.

## Add your own action
Open your project's `data/input.json` (double-click it in the Assets panel; if there is none, make one) and add the
action with its bindings:

```
{
  "actions": {
    "dash": ["key:Q", "pad:B"]
  }
}
```

Bindings are `key:<key name>`, `mouse:left|right|middle`, `pad:<A B X Y LB RB LS RS Back Start Up Down Left Right>`
and `axis:<LX+ LX- LY+ LY- RX+ RX- RY+ RY- LT RT>`. Save: the action is in the Input panel and in the players'
Options at once. Then use it:
- Luau: `if input.pressed("dash") then ... end` (`input.down` while held, `input.value` for triggers and sticks
  from 0 to 1).
- C++ game code: `actions().pressed("dash", input, pad)`.

## Players rebind in Options
Every game has **Options > Controls** in its pause menu: players press-to-bind any action for keyboard and pad,
pick hold or toggle where you allowed it, and set up unknown controllers with a short wizard. Their choices are saved
for them only and never change your project's defaults.

## Split-screen
Player 1 uses the keyboard, the mouse and the first gamepad touched. Pressing **Start** on another pad adds a
split-screen player who plays with that pad; scripts ask with a player number: `input.pressed("jump", 2)`.

## Testing without a pad
`input.vpad add` in the Console adds a virtual gamepad; `input.vpad 0 A` presses its A button. `input.key W 120`
holds W for 120 frames. Agents and test scripts use these.

See also: [Game UI](game-ui.md) (menus work with the same actions), [Scripting in Luau](scripting-luau.md).
