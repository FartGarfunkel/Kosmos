# Working with an AI agent

Kosmos is made so that you and an AI agent can work in the same scene at the same time. The agent talks to the
editor through the **live API**, on your own computer only. Everything it does shows up:
- in the Console, as `AI > ...` lines;
- above the view, as a pulsing "AI:" note;
- in the **History** panel, marked **AI**.

## Undo stays yours
Each thing the agent does is its own step in the History. **Ctrl+Z** undoes *your* last step, never the agent's later
work. The agent's own `undo` takes back only its own steps. Any step can be undone from the History panel. If
someone changed the same setting since, the newer value is kept and a note says so.

## Connecting an agent
- **Command line**: `tools/kctl <command>` runs any console command, e.g. `tools/kctl ent.list` or
  `tools/kctl shot view.png --window`.
- **MCP** (Claude, and other tools that speak the Model Context Protocol): add this to the tool's MCP settings
  (the path is where Kosmos is):
```
{"command": "python3", "args": ["/path/to/Kosmos/tools/kosmos-mcp"]}
```
  Every console command becomes a tool. The scene, the selection, the log and the change feed can be read as
  resources. Add `"--compact"` to the args to list only a few search-and-run tools (for agents with little room).
  With `"--name", "Claude"` the History shows which agent did what.

## What agents can use
- `help` lists every command, and `help.reference` describes every component, setting and behaviour.
- `create <item>`, `ent.set`, `batch` (many edits as one undo step), `selection`, `editor.state`.
- `events`: the change feed. It tells the agent what *you* changed (which entity, which settings), so it can follow
  along.
- `problems`: build, script and file errors, with file and line.
- `test.run <file>`: a scripted playtest that presses keys and checks results. It reports PASS or FAIL. For example:
```
{"name": "a box falls", "steps": [
  {"do": "cmd", "cmd": "create cube"},
  {"do": "cmd", "cmd": "play"},
  {"do": "until", "cmd": "ent.get Box", "path": "pos.1", "op": "<", "value": 0, "max": 5},
  {"do": "key", "key": "W", "hold": 60},
  {"do": "shot", "path": "after.png"}]}
```
  Steps: `cmd`, `key`, `mouse`, `look`, `pad`, `padaxis`, `click`, `keys`, `type`, `expect`, `until`, `shot`,
  `report`. `test.run file.json wait` answers when the test is done.
