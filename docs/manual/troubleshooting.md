# When something goes wrong

## The Problems panel
Errors and warnings are collected in **Problems** (bottom of the window). A red "N errors" button appears above the
view when there are any. It lists:
- **build**: errors in the game's C++ code after F7, with file and line;
- **lua**: script errors, with file and line;
- **shader**: errors in `shaders/*.glsl`;
- **json**: a data file that is not valid JSON (with the line and column);
- **asset**: a model, texture, sound or script that is missing or broken;
- **scene**: an entity using a behaviour that does not exist, or a component the game code no longer has;
- **behaviour**: game code that failed while playing (see below).

Click a problem to open the file at that line, or to select the entity.

## If Kosmos crashes
Kosmos writes a crash report and a copy of everything you had open, unsaved changes included, and then starts
again. It asks whether to **Restore my work**. The report (**Help > Open the crash reports folder**) says what was
running when it crashed: which behaviour, on which entity.

## If game code fails while playing
If a behaviour throws an error, Kosmos switches it off for that one entity and keeps going. The Problems panel shows
which one and why. It gets another chance at the next Play; **Switch behaviours on** in the Problems panel tries it
again at once.

## Other things to try
- **Undo** (Ctrl+Z) and the **History** panel undo any step.
- **File > Recover autosave backup** opens the backups made every two minutes.
- **View > Reset layout** brings back panels that went missing.
- **Game > Build game code** (F7) after changing C++ code; the game swaps it in.
