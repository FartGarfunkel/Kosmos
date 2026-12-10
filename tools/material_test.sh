#!/bin/bash
# tools/material_test.sh: material assets + surface shaders regression on the sandbox project (port 8005; userdir and
# scene under ~/.cache/kosmos-polishC; it deletes the TestStripes/TestDissolve materials it makes; KEEP=1 keeps them running)
cd ~/.cache/kosmos-worktrees/polishC
export KOSMOS_PORT=8005; K=tools/kctl
M=projects/sandbox/materials
rm -f $M/TestStripes.* $M/TestDissolve.*
U=~/.cache/kosmos-polishC/m; rm -rf $U
tools/headless.sh $U --project sandbox --live-port 8005 &
timeout 120 $K wait-ready >/dev/null
fails=0
ok() { if [ "$2" == "$3" ]; then echo "  OK   $1"; else echo "  FAIL $1: got '$2', want '$3'"; fails=$((fails+1)); fi; }
jq_() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
SH=~/.cache/kosmos-polishC/shots; mkdir -p $SH
echo "1 two lanterns in front of the camera"
A=$($K prefab.spawn data/samples/Lantern/Lantern.glb | jq_ "d['id']")
B=$($K prefab.spawn data/samples/Lantern/Lantern.glb | jq_ "d['id']")
$K lua "local a, b = scene.get($A), scene.get($B); a.name = 'LanternA'; b.name = 'LanternB'; b.position = a.position + vec3(1.2, 0, 0); a.position = a.position - vec3(1.2, 0, 0)" >/dev/null
$K wait 10 >/dev/null
echo "2 material.new stripes on A"
R=$($K material.new TestStripes stripes $A)
ok "compiled" "$(echo "$R" | jq_ "d['compiled']")" "True"
ok "params from uniforms" "$(echo "$R" | jq_ "' '.join(p['name'] for p in d['params'])")" "colourA colourB width speed pulse"
ok "slider range parsed" "$(echo "$R" | jq_ "[p['range'] for p in d['params'] if p['name']=='speed'][0]")" "[-5.0, 5.0]"
ok "vec3 default parsed" "$(echo "$R" | jq_ "[p['default'] for p in d['params'] if p['name']=='colourB'][0]")" "[0.1, 0.3, 0.9]"
ok "colour hint parsed" "$(echo "$R" | jq_ "[p['colour'] for p in d['params'] if p['name']=='colourB'][0]")" "True"
ok "A uses it" "$($K ent.get $A MeshRenderer.material)" "projects/sandbox/materials/TestStripes.material.json"
echo "3 set a parameter, undo, redo"
$K material.set TestStripes pulse 3 >/dev/null; $K wait 3 >/dev/null
ok "saved in the file" "$(python3 -c "import json;print(json.load(open('$M/TestStripes.material.json'))['params'].get('pulse'))")" "3"
ok "info shows it" "$($K material.info TestStripes | jq_ "[p['value'] for p in d['params'] if p['name']=='pulse'][0]")" "3"
$K undo >/dev/null; $K wait 30 >/dev/null; sleep 0.5   # (the material file is read again on a 0.3 s poll)
ok "undo: file back" "$(python3 -c "import json;print(json.load(open('$M/TestStripes.material.json'))['params'].get('pulse'))")" "None"
ok "undo: value back" "$($K material.info TestStripes | jq_ "[p['value'] for p in d['params'] if p['name']=='pulse'][0]")" "0.0"
$K redo >/dev/null; $K wait 30 >/dev/null; sleep 0.5
ok "redo" "$($K material.info TestStripes | jq_ "[p['value'] for p in d['params'] if p['name']=='pulse'][0]")" "3"
echo "4 a compile error, hot reload"
cp $M/TestStripes.surface.glsl $M/TestStripes.surface.glsl.bak
LN=$(grep -n "s.albedo = mix" $M/TestStripes.surface.glsl | cut -d: -f1)
sed -i 's/s.albedo = mix(colourA, colourB, t) \* s.albedo;/s.albedo = mix(colourA, colourB, t) * nope;/' $M/TestStripes.surface.glsl
$K wait 30 >/dev/null; sleep 1; $K wait 5 >/dev/null
ok "error reported" "$($K material.info TestStripes | jq_ "'TestStripes.surface.glsl:$LN' in d['error']")" "True"
ok "still compiled (last good program)" "$($K material.info TestStripes | jq_ "d['compiled']")" "True"
ok "in Problems at the line" "$($K problems errors | jq_ "any(p['file'].endswith('TestStripes.surface.glsl') and p['line']==$LN for p in d['problems'])")" "True"
cp $M/TestStripes.surface.glsl.bak $M/TestStripes.surface.glsl; rm $M/TestStripes.surface.glsl.bak; touch $M/TestStripes.surface.glsl
$K wait 30 >/dev/null; sleep 1; $K wait 5 >/dev/null
ok "fixed: no error" "$($K material.info TestStripes | jq_ "d['error']")" ""
ok "fixed: Problems clear" "$($K problems errors | jq_ "any(p['file'].endswith('TestStripes.surface.glsl') for p in d['problems'])")" "False"
echo "5 a new uniform in the shader appears as a parameter"
sed -i 's|^uniform float pulse = 0.0;.*|&\nuniform float extra = 1.5;   // [0, 3] added while running|' $M/TestStripes.surface.glsl
sed -i 's|  s.emission += colourB|  s.roughness *= extra;\n  s.emission += colourB|' $M/TestStripes.surface.glsl
$K wait 30 >/dev/null; sleep 1; $K wait 5 >/dev/null
ok "new parameter" "$($K material.info TestStripes | jq_ "[p['default'] for p in d['params'] if p['name']=='extra']")" "[1.5]"
echo "6 dissolve on B (alphaClip)"
R=$($K material.new TestDissolve dissolve $B)
ok "dissolve compiled" "$(echo "$R" | jq_ "d['compiled'] and d['alphaClip']==0.5")" "True"
echo "7 the editing material file by hand reloads"
python3 - <<PY
import json
p='$M/TestDissolve.material.json'; j=json.load(open(p)); j['params']['amount']=0.3; json.dump(j,open(p,'w'))
PY
$K wait 30 >/dev/null; sleep 1; $K wait 5 >/dev/null
ok "file edit reloaded" "$($K material.info TestDissolve | jq_ "[p['value'] for p in d['params'] if p['name']=='amount'][0]")" "0.3"
echo "8 scene save/load keeps the material"
$K scene.save ~/.cache/kosmos-polishC/tests/mat_scene.json >/dev/null
$K scene.open ~/.cache/kosmos-polishC/tests/mat_scene.json >/dev/null; $K wait 10 >/dev/null
ok "loaded" "$($K ent.get LanternB MeshRenderer.material)" "projects/sandbox/materials/TestDissolve.material.json"
$K problems errors | jq_ "'  problems: %d %s' % (d['errors'], [p['message'][:90] for p in d['problems']])"
if [ -z "$KEEP" ]; then rm -f $M/TestStripes.* $M/TestDissolve.*; rmdir $M 2>/dev/null; $K quit >/dev/null; fi
echo "$fails failure(s)"
exit $fails
