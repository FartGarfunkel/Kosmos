#!/usr/bin/env python3
# World store endurance test (persistence and streaming): digging and building at 14 edits a second, voxel boxes on a
# grid, dropped streamed props, flights of 300 m every 30 s, world-store autosaves every 20 s; stats each minute
# (world.status mainThread: persistence time per frame, wall and thread CPU). Then, in a fresh engine, the world is
# loaded and every probe point compared.
#   tools/headless.sh <userdir> --project sandbox --live-port 7979 &
#   KOSMOS_PORT=7979 tools/endurance_world.py run 1800 out.json      (seconds)
#   KOSMOS_PORT=7979 tools/kctl quit; tools/headless.sh <same userdir> --project sandbox --live-port 7979 &
#   KOSMOS_PORT=7979 tools/endurance_world.py verify 0 out.json
import json, os, urllib.request, urllib.error, time

PORT = int(os.environ.get("KOSMOS_PORT", "7979"))


def cmd(line, timeout=600, port=None):
    base = f"http://127.0.0.1:{port or PORT}"
    req = urllib.request.Request(base + "/cmd", data=line.encode(), method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            t = r.read().decode()
    except urllib.error.HTTPError as e:
        t = e.read().decode()
    try:
        return json.loads(t)
    except Exception:
        return t


def wait(cond, timeout=60, step=0.2):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if cond():
            return True
        time.sleep(step)
    return False

# endurance: digging/building/flying with world-store autosaves; then reload equality in a fresh engine
import json, random, time, sys, os
mode = sys.argv[1]            # run | verify
dur = float(sys.argv[2]) if len(sys.argv) > 2 else 120
out = sys.argv[3] if len(sys.argv) > 3 else "endurance.json"
c = cmd
random.seed(77)
def ground(x, z):
    hi, lo = 80.0, -60.0
    if c(f"terrain.info Land {x} {lo} {z}")["density"] > 0: return lo
    for _ in range(18):
        m = (hi + lo) / 2
        (hi, lo) = (m, lo) if c(f"terrain.info Land {x} {m} {z}")["density"] < 0 else (hi, m)
    return (hi + lo) / 2
if mode == "run":
    print(c("play")); time.sleep(1)
    print(c("world.autosave 20"))
    print({x: v for x, v in c("world.open endurance").items() if x in ("open", "dir")})
    ents = c("ent.list")
    player = next(e["id"] for e in (ents if isinstance(ents, list) else ents["entities"]) if e["name"].startswith("Player"))
    grid = None
    r = c("voxel.test wall 0.1"); print("grid", r)
    if isinstance(r, dict): grid = r.get("entity") or r.get("id")
    log = []
    probes = []
    head = [0.0, 0.0]; heading = 0.0
    gy = ground(*head)
    t0 = time.time(); nEdits = 0; lastStats = 0; lastFly = t0; lastBuild = 0; flights = 0; builds = 0; lastDrop = 0; drops = 0
    while time.time() - t0 < dur:
        it = time.time()
        lines = []
        for i in range(7):
            heading += random.uniform(-0.15, 0.15)
            head[0] += 0.1 * __import__("math").cos(heading); head[1] += 0.1 * __import__("math").sin(heading)
            kind = "add" if nEdits % 7 == 6 else "dig"
            y = gy - 1.2 + random.uniform(-0.6, 0.6) + (1.6 if kind == "add" else 0)
            lines.append(f"terrain.edit Land {kind} {head[0]:.3f} {y:.3f} {head[1]:.3f} {random.uniform(1.0, 1.8):.2f}")
            if nEdits % 25 == 0: probes.append([round(head[0], 3), round(gy - 1.2, 3), round(head[1], 3)])
            nEdits += 1
        c("batch " + " ; ".join(lines))
        if grid and time.time() - lastBuild > 5:   # building: voxel boxes on the grid
            lastBuild = time.time(); builds += 1
            x0, y0, z0 = random.randint(0, 30), random.randint(0, 20), random.randint(0, 3)
            c(f"voxel.box {grid} {x0} {y0} {z0} {x0+3} {y0+3} {z0+1} {random.choice(['rock','soil','sand'])}")
        if time.time() - lastDrop > 10:   # dropped things: streamed entities (cells)
            lastDrop = time.time(); drops += 1
            r = c(f"ent.create Drop{drops} 2 Streamed")
            if isinstance(r, dict) and "id" in r: c(f"ent.set {r['id']} pos [{head[0]:.2f},{gy + 0.5:.2f},{head[1]:.2f}]")
        if time.time() - lastFly > 30:   # flying: the player jumps 300 m along a path; digging carries on there
            lastFly = time.time(); flights += 1
            head = [head[0] + 300 * __import__("math").cos(flights), head[1] + 300 * __import__("math").sin(flights)]
            c(f"world.teleport {head[0]:.1f} {head[1]:.1f}")
            gy = ground(*head)
        if time.time() - lastStats > 60 or time.time() - t0 >= dur:
            lastStats = time.time()
            ws = c("world.status"); ti = c("terrain.info Land"); ss = c("stream.status"); st = c("stats")
            row = {"t": round(time.time() - t0), "edits": nEdits, "live": ti["live"], "bakedChunks": ti["bakedChunks"], "bakes": ti["bakes"],
                   "saves": ws["saves"], "diskMB": round(ws["diskBytes"] / 1e6, 2), "files": ws["files"], "persistMain": ws["mainThread"],
                   "lastCaptureMainMs": ws["lastCaptureMainMs"], "worstSliceMs": ws["worstSliceMs"], "lastSaveMs": ws["lastSaveMs"],
                   "sceneKB": round(ws["lastSceneBytes"] / 1024, 1), "io": ws["ioPending"], "holds": ss["holdsReleased"], "worstHoldMs": ss["worstHoldMs"],
                   "fps": st.get("fps") if isinstance(st, dict) else None, "flights": flights, "builds": builds, "drops": drops, "cells": ws["cells"], "grids": ws["grids"]}
            print(json.dumps(row)); sys.stdout.flush(); log.append(row)
        time.sleep(max(0, 0.5 - (time.time() - it)))
    c("world.save wait"); time.sleep(1)
    dens = [c(f"terrain.info Land {p[0]} {p[1]} {p[2]}")["density"] for p in probes]
    gridStats = c(f"voxel.stats {grid}") if grid else {}
    final = {"log": log, "probes": probes, "dens": dens, "terrain": c("terrain.info Land"), "world": c("world.status"),
             "entities": len(ents if isinstance(ents, list) else ents["entities"]), "grid": grid, "gridStats": gridStats}
    json.dump(final, open(out, "w"))
    print("final", {x: final["terrain"][x] for x in ("editSeq", "editBase", "live", "bakedChunks", "bakedBytes")})
else:
    d = json.load(open(out))
    print(c("play")); time.sleep(0.5)
    t0 = time.time()
    s = c("world.open endurance load"); print("load cmd %.1f ms" % ((time.time() - t0) * 1000))
    wait(lambda: c("stream.status")["holds"] == [], 30)
    print("stream", {x: v for x, v in c("stream.status").items() if x in ("holdsReleased", "lastHoldMs", "worstHoldMs")})
    # every probe's region in memory before comparing
    t1 = time.time()
    wait(lambda: all(c(f"stream.ready 2 {p[0]} {p[1]} {p[2]} 2")["ready"] or True for p in d["probes"]) and all(t["loading"] == 0 for t in c("world.status")["terrains"].values()), 30)
    for p in d["probes"]: c(f"stream.ready 2 {p[0]} {p[1]} {p[2]} 2")
    wait(lambda: all(t["loading"] == 0 for t in c("world.status")["terrains"].values()), 30)
    print("probe regions in after %.0f ms" % ((time.time() - t1) * 1000))
    ti = c("terrain.info Land")
    print("terrain", {x: ti[x] for x in ("editSeq", "editBase", "live", "bakedChunks")}, "was", {x: d["terrain"][x] for x in ("editSeq", "editBase", "live", "bakedChunks")})
    # read densities: regions load as they are touched (stubs answer from the generator until then): ask twice
    for _ in range(2):
        for p in d["probes"]: c(f"terrain.info Land {p[0]} {p[1]} {p[2]}")
        wait(lambda: all(t["loading"] == 0 for t in c("world.status")["terrains"].values()), 20)
    dens = [c(f"terrain.info Land {p[0]} {p[1]} {p[2]}")["density"] for p in d["probes"]]
    diffs = [abs(a - b) for a, b in zip(d["dens"], dens)]
    print("probes", len(diffs), "maxdiff", max(diffs) if diffs else 0, "sign flips", sum(1 for a, b in zip(d["dens"], dens) if (a < 0) != (b < 0)))
    if d.get("grid"):
        g = c(f"voxel.stats {d['grid']}")
        print("grid voxels before/after", d["gridStats"].get("voxels") if isinstance(d["gridStats"], dict) else None, g.get("voxels") if isinstance(g, dict) else g)
    ws = c("world.status"); print("disk", ws["diskBytes"], "files", ws["files"], ws["terrains"])
