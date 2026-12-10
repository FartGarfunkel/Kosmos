# Third-party code copied into Kosmos files

Whole vendored libraries are listed in `VERSIONS.md` with their licence files in their folders. This file lists code
**ported into Kosmos's own files** from other permissively licensed projects (docs/RESEARCH.md §28). Exported games
must ship this file.

| Kosmos file | From (project, path) | Licence | Copyright |
|---|---|---|---|
| `engine/savegame.cpp` (backup, importBackup) | DokuQuest `src/ui/worlds.cpp` (backupWorldFolder, importWorldZip) | owner's own | the owner |
