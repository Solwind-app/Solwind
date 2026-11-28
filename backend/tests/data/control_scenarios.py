#!/usr/bin/env python3
# The fan control scenarios tst_controlgolden runs through control_probe: a fixed set (the safety limit and its
# hysteresis, curves going up and down, handing back with retries, max fan, another config, quitting, failed speeds,
# changes outside Solwind, profiles by name, the status text, read-only and stopped drivers, the 2% threshold and the
# exact ends) and N random ones from a fixed seed, so the file is the same every time.
#   python3 -I control_scenarios.py [N] > control_scenarios.jsonl
# Each line: { settings (the settings file, or null), sim (what the driver reports: running, readOnly, config,
# fixedSaved, fans), clock0, steps: [ { op: read | readStart | readEnd | finish | finishAll | clock | gpu | simFan |
# simFans | sim | hold | quiet | setFan | setGlobal | setGlobalOn | apply | boost | safety | save | remove | quit, ... } ] }
import json, random, sys
N = int(sys.argv[1]) if len(sys.argv) > 1 else 150
rnd = random.Random(3025)
NAMES = ["CPU Fan", "GPU Fan", "Aux Fan"]
CLOCK0 = 1761400000000

def st(mode=None):
    pts = sorted(rnd.sample(range(30, 101), rnd.randint(2, 6)))
    return {"mode": rnd.choice([0, 1, 1, 2, 2, 2]) if mode is None else mode,
            "fixed": rnd.choice([0, 0.005, 0.25, 0.333, 0.37, 0.4, 0.5, 0.995, 1]),
            "curve": [{"t": t, "s": rnd.randint(0, 100)} for t in pts], "smooth": rnd.random() < 0.7,
            "src": rnd.choice(["cpu", "gpu", "max"]), "hyst": rnd.randint(0, 10)}
def temp(): return rnd.choice([None] + [rnd.randint(120, 400) / 4 for _ in range(30)] + [88, 89, 90, 91, 86.5, 87])
def fan(i): return {"name": NAMES[i], "temp": rnd.choice([45, 50.5, 62.25, 71, 88, 91]), "auto": rnd.random() < 0.8,
                    "critical": False, "current": 30, "target": rnd.choice([30, 40, 55])}
def profile(name, nf):
    p = {"name": name, "fans": {str(i): st() for i in range(nf) if rnd.random() < 0.7}}
    if rnd.random() < 0.5: p["global"] = {"on": rnd.random() < 0.5, "st": st()}
    return p
def settings(nf):
    if rnd.random() < 0.15: return None
    d = {"version": 1, "configs": {}}
    c = {}
    if rnd.random() < 0.7: c["fans"] = {str(i): st() for i in range(nf) if rnd.random() < 0.6}
    if rnd.random() < 0.4: c["global"] = {"on": rnd.random() < 0.5, "st": st()}
    if rnd.random() < 0.4: c["profiles"] = [profile(n, nf) for n in rnd.sample(["Mine", "Gece", "İş", "Other"], rnd.randint(1, 3))]
    if rnd.random() < 0.3: c["active"] = rnd.choice(["quiet", "Mine", "", "Sessiz", "balanced"])
    d["configs"]["TestA"] = c
    if rnd.random() < 0.3: d["configs"]["TestB"] = {"fans": {"0": st()}, "global": {"on": rnd.random() < 0.5, "st": st()}}
    if rnd.random() < 0.3: d["safety"] = rnd.choice([70, 80, 85, 95, 100])
    if rnd.random() < 0.2: d["notify"] = rnd.choice([{"profile": False}, {"enabled": False}])
    if rnd.random() < 0.25: d["ui"] = {"lang": "tr"}
    return d

def scenario():
    nf = rnd.choice([1, 2, 2, 2, 3])
    sim = {"running": rnd.random() < 0.9, "readOnly": rnd.random() < 0.08, "config": "TestA", "fileConfig": "TestA",
           "fixedSaved": rnd.random() < 0.5, "fans": [fan(i) for i in range(nf)]}
    steps, cur = [], nf
    W8 = [("read", 30), ("finish", 14), ("finishAll", 8), ("clock", 8), ("temp", 10), ("gpu", 3), ("setFan", 5),
          ("setGlobal", 2), ("setGlobalOn", 2), ("apply", 4), ("boost", 2.5), ("safety", 1), ("save", 1), ("remove", 1),
          ("ext", 3), ("running", 1.5), ("readOnly", 0.7), ("config", 0.7), ("fans", 0.5), ("hold", 0.7),
          ("quiet", 0.7), ("split", 1.5), ("fail", 1.5)]
    ops, wts = zip(*W8)
    for _ in range(rnd.randint(15, 45)):
        op = rnd.choices(ops, wts)[0]
        if op in ("read", "finishAll"): steps.append({"op": op, "ok": True} if op == "finishAll" else {"op": op})
        elif op == "finish": steps.append({"op": "finish", "ok": True})
        elif op == "fail": steps.append({"op": rnd.choice(["finish", "finishAll"]), "ok": False, "err": "Error: boom"})
        elif op == "clock": steps.append({"op": "clock", "ms": rnd.choice([500, 2000, 3999, 4000, 5000, 20000, 60000, 300000])})
        elif op == "temp":
            t = temp()
            for i in range(cur): steps.append({"op": "simFan", "fan": i, "temp": t if rnd.random() < 0.8 else temp()})
        elif op == "gpu": steps.append({"op": "gpu", "v": rnd.choice([None, 45, 70, 89, 90, 93])})
        elif op == "setFan": steps.append({"op": "setFan", "fan": rnd.randrange(3), "st": st()})
        elif op == "setGlobal": steps.append({"op": "setGlobal", "st": st()})
        elif op == "setGlobalOn": steps.append({"op": "setGlobalOn", "on": rnd.random() < 0.5})
        elif op == "apply":
            steps.append({"op": "apply", "ipc": rnd.random() < 0.5, "name": rnd.choice(
                ["auto", "quiet", "balanced", "performance", "Quiet", "QUIET", "Sessiz", "Dengeli", "Performans", "NBFC Auto",
                 "NBFC Otomatik", "Mine", "mine", "Gece", "İş", "Other", " quiet ", "nope", ""])})
        elif op == "boost": steps.append({"op": "boost", "min": rnd.choice([0, 0, -1, 1, 5, 2])})
        elif op == "safety": steps.append({"op": "safety", "v": rnd.choice([70, 75, 85, 90, 100])})
        elif op == "save": steps.append({"op": "save", "name": rnd.choice(["Mine", "Gece", "İş", "Yeni"])})
        elif op == "remove": steps.append({"op": "remove", "name": rnd.choice(["Mine", "Gece", "İş", "Other", "nope"])})
        elif op == "ext":
            i = rnd.randrange(3)
            k = rnd.choice(["auto", "target", "critical"])
            steps.append({"op": "simFan", "fan": i, k: rnd.random() < 0.5 if k != "target" else rnd.choice([0, 30, 41, 77, 100])})
        elif op == "running": steps.append({"op": "sim", "running": rnd.random() < 0.6})
        elif op == "readOnly": steps.append({"op": "sim", "readOnly": rnd.random() < 0.5})
        elif op == "config": steps.append({"op": "sim", "config": rnd.choice(["TestA", "TestB", ""])})
        elif op == "fans":
            cur = rnd.choice([0, 1, 2, 3])
            steps.append({"op": "simFans", "fans": [fan(i) for i in range(cur)]})
        elif op == "hold": steps.append({"op": "hold", "v": rnd.random() < 0.6})
        elif op == "quiet": steps.append({"op": "quiet", "ms": rnd.choice([1000, 5000, 6000])})
        elif op == "split":
            steps.append({"op": "readStart"})
            steps.append(rnd.choice([{"op": "finish", "ok": True}, {"op": "finishAll", "ok": True},
                                     {"op": "simFan", "fan": 0, "auto": True}]))
            steps.append({"op": "readEnd"})
    if rnd.random() < 0.35:
        # Quitting is the end: after it only the commands finish (no read: solwindd doesn't restore any more then)
        steps.append({"op": "quit"})
        for _ in range(rnd.randint(1, 3)): steps.append(rnd.choice([{"op": "finish", "ok": True}, {"op": "finishAll", "ok": True},
                                                                   {"op": "clock", "ms": 1000}]))
    return {"settings": settings(nf), "sim": sim, "clock0": CLOCK0, "steps": steps}

def fixed():
    S = lambda **k: dict({"mode": 1, "fixed": 0.4, "curve": [{"t": 40, "s": 20}, {"t": 80, "s": 100}], "smooth": True,
                          "src": "cpu", "hyst": 3}, **k)
    sim2 = lambda **k: dict({"running": True, "readOnly": False, "config": "TestA", "fileConfig": "TestA", "fixedSaved": False,
                             "fans": [{"name": "CPU Fan", "temp": 50, "auto": True, "critical": False, "current": 30, "target": 30},
                                      {"name": "GPU Fan", "temp": 50, "auto": True, "critical": False, "current": 30, "target": 30}]}, **k)
    sv = lambda c: {"version": 1, "configs": {"TestA": c}}
    R, F = {"op": "read"}, {"op": "finishAll", "ok": True}
    T = lambda t: [{"op": "simFan", "fan": 0, "temp": t}, {"op": "simFan", "fan": 1, "temp": t}]
    out = []
    # Safety limit and its hysteresis (C-7)
    out.append({"settings": sv({"fans": {"0": S()}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F] + sum([T(t) + [R, F] for t in (89, 90, 88, 87.5, 87, 86.9, 90.5)], [])})
    # Curve: up at once, down by hysteresis and at most 5% a round (C-9)
    out.append({"settings": sv({"fans": {"0": S(mode=2, hyst=4), "1": S(mode=2, smooth=False)}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F] + sum([T(t) + [R, F] for t in (70, 78, 60, 58, 50, 45, 44, 30, 30, 30)], [])})
    # Handing a fan back: retried every 4 s, at most 5 times, then reported (C-12)
    out.append({"settings": sv({"fans": {"0": S()}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F, R, {"op": "setFan", "fan": 0, "st": S(mode=0)}, {"op": "finish", "ok": False, "err": "Error: x"}]
                         + sum([[{"op": "simFan", "fan": 0, "auto": False}, {"op": "clock", "ms": 4000}, R, {"op": "finish", "ok": False, "err": "Error: x"}] for _ in range(7)], [])})
    # Max fan for a minute, then back (B-1..B-5)
    out.append({"settings": sv({"fans": {"1": S(mode=2)}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F, {"op": "boost", "min": 1}, F, R, {"op": "clock", "ms": 59999}, R, F, {"op": "clock", "ms": 1}, R, F, R]})
    # Another config with its own settings (CF-1)
    out.append({"settings": {"version": 1, "configs": {"TestA": {"fans": {"0": S()}}, "TestB": {"global": {"on": True, "st": S(fixed=0.7)}}}},
                "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F, {"op": "sim", "config": "TestB"}, R, F, R, F, {"op": "sim", "config": "TestA"}, R, F, R]})
    # Quit while NBFC runs; quit while it doesn't, with fixed speeds saved (QT-2, QT-3)
    out.append({"settings": sv({"fans": {"0": S()}}), "sim": sim2(), "clock0": CLOCK0, "steps": [R, F, {"op": "quit"}, F]})
    out.append({"settings": sv({"fans": {"0": S()}}), "sim": sim2(fixedSaved=True), "clock0": CLOCK0,
                "steps": [R, F, {"op": "sim", "running": False}, R, {"op": "quit"}, F, {"op": "clock", "ms": 1000}]})
    # A failed speed: reported, but not while an admin action explains it (C-11)
    out.append({"settings": sv({"fans": {"0": S(), "1": S(fixed=0.6)}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, {"op": "finish", "ok": False, "err": "Error: boom"}, F, {"op": "quiet", "ms": 5000}, R,
                          {"op": "simFan", "fan": 0, "auto": True}, R, {"op": "finishAll", "ok": False, "err": "Error: boom"}, R]})
    # Changed outside Solwind, critical mode, a read that started before the command ended (C-3, C-4)
    out.append({"settings": sv({"fans": {"0": S(), "1": S()}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F, R, {"op": "simFan", "fan": 0, "target": 77}, R, F, {"op": "simFan", "fan": 1, "critical": True, "target": 100},
                          R, F, {"op": "setFan", "fan": 0, "st": S(fixed=0.55)}, {"op": "readStart"}, F, {"op": "readEnd"}, R, F, R]})
    # Profiles by name, in Turkish, from the terminal, with the notification switched off (PR-*, NT-7)
    out.append({"settings": {"version": 1, "ui": {"lang": "tr"}, "configs": {"TestA": {"profiles": [{"name": "Mine", "fans": {"0": S()}}]}}},
                "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F, {"op": "apply", "name": "Sessiz", "ipc": True}, F, {"op": "apply", "name": "mine", "ipc": True},
                          {"op": "apply", "name": "nope", "ipc": True}, {"op": "save", "name": "Gece"}, {"op": "apply", "name": "Dengeli", "ipc": False},
                          {"op": "remove", "name": "Mine"}, {"op": "apply", "name": "Mine", "ipc": True}, R, F]})
    # The status text (`solwind status`) in Turkish with speeds of 0..5% (the chained .arg() made "%%5" a placeholder
    # again, SPEC.md §21e), and temperatures right between two decimals (Number.toFixed: a half goes up)
    out.append({"settings": {"version": 1, "ui": {"lang": "tr"}, "configs": {"TestA": {"fans": {"0": S(fixed=0.01), "1": S(fixed=0.05)}}}},
                "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F, R, F, R, {"op": "setFan", "fan": 0, "st": S(fixed=0)}, F, R]
                         + sum([T(t) + [{"op": "gpu", "v": g}, R] for t, g in ((45.25, 50.5), (45.75, 49.5), (0.05, 0.5), (50, None))], [])
                         + sum([[{"op": "simFan", "fan": 0, "current": c}, {"op": "simFan", "fan": 1, "current": 5 - c}, R]
                                for c in (0, 1, 5, 6, 0.4, 100)], [])})
    # Read-only and stopped NBFC: nothing written, max fan refused (C-1, B-2)
    out.append({"settings": sv({"fans": {"0": S()}}), "sim": sim2(readOnly=True), "clock0": CLOCK0,
                "steps": [R, F, {"op": "boost", "min": 5}, {"op": "sim", "readOnly": False}, R, F, {"op": "boost", "min": -1}, F,
                          {"op": "sim", "running": False}, R, R, {"op": "boost", "min": 0}, {"op": "sim", "running": True}, R, F]})
    # Small temperature steps: the 2% threshold and the exact 0% / 100% ends (C-10)
    out.append({"settings": sv({"fans": {"0": S(mode=2, hyst=0, curve=[{"t": 40, "s": 0}, {"t": 80, "s": 100}])}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F] + sum([T(t) + [R, F] for t in (50, 50.4, 50.8, 51.2, 52, 52.4, 53.2, 79.6, 80, 79.8, 78.8)], [])})
    # Down 5% a round from 51% to 1%, then the last 1% to 0% (only the exact-end rule sends that)
    out.append({"settings": sv({"fans": {"0": S(mode=2, hyst=0, curve=[{"t": 40, "s": 0}, {"t": 80, "s": 100}])}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F] + sum([T(t) + [R, F] for t in [60.4] + [30] * 12], [])})
    # Another config while max fan runs: nothing handed back then (CF-1, B-3)
    out.append({"settings": {"version": 1, "configs": {"TestA": {"fans": {"0": S()}}, "TestB": {"fans": {"1": S(fixed=0.6)}}}},
                "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F, {"op": "boost", "min": -1}, F, R, {"op": "sim", "config": "TestB"}, R, F, R, F,
                          {"op": "boost", "min": 0}, F, R, F, R]})
    # No temperature at all: a Fixed fan keeps its speed for 15 s, then full speed; a Curve fan keeps its last level,
    # then full speed; exactly at 15000 ms, not a millisecond before; its setting again once a temperature is read
    NT = [{"op": "simFan", "fan": 0, "temp": None}, {"op": "simFan", "fan": 1, "temp": None}, {"op": "gpu", "v": None}]
    out.append({"settings": sv({"fans": {"0": S(), "1": S(mode=2)}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F] + NT + [R, F, {"op": "clock", "ms": 14999}, R, F, {"op": "clock", "ms": 1}, R, F,
                                        {"op": "clock", "ms": 5000}, R, F] + T(50) + [R, F, R]})
    # A Fixed fan whose own temperature is gone while the GPU's is read: the safety limit still sees heat, so it stays
    # at its setting (a Curve fan following the CPU goes to full speed after 15 s)
    out.append({"settings": sv({"fans": {"0": S(), "1": S(mode=2)}}), "sim": sim2(), "clock0": CLOCK0,
                "steps": [R, F, {"op": "simFan", "fan": 0, "temp": None}, {"op": "simFan", "fan": 1, "temp": None},
                          {"op": "gpu", "v": 60}, R, F, {"op": "clock", "ms": 16000}, R, F, {"op": "clock", "ms": 1000}, R, F]})
    return out

scs = fixed() + [scenario() for _ in range(N)]
for s in scs: sys.stdout.write(json.dumps(s, ensure_ascii=False) + "\n")
