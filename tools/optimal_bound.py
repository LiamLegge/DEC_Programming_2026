"""Best-case bound for each test disaster: a time-expanded linear program.

Reads docs/data/bridgewater_runs.js (written by tools/demo_export.cpp) and
writes docs/data/bridgewater_optimal.js. For every held-out test disaster it
solves, with every event known from minute 0:

  minimise  stranded people (first), then total person-minutes until safe

over a copy of the road network for each minute 0..H, then bisects H to find
the earliest minute by which that many people can all be safe. Three flows move on it:
car evacuees (people, 6 to a car), EMS vans, and EMS passengers who can only
ride in vans (at most 10 per van). Roads admit capacity/60 vehicles per minute
in both directions together, scaled by the condition in force; closed shelters
stop admitting; beds include the places tents bring.

Vans may be fractional, loading takes no time and passengers may change vans,
so this is a relaxation of the real problem: its result is at least as good
as any real plan with the same roads, shelters and vehicles. It is the ceiling
we compare the planners against.

    python tools/optimal_bound.py
"""
import json
import math
import os
import sys
import time

import numpy as np
import scipy.sparse as sp
from scipy.optimize import linprog

ROOT = os.path.join(os.path.dirname(__file__), "..")
RUNS = os.path.join(ROOT, "docs", "data", "bridgewater_runs.js")
OUT = os.path.join(ROOT, "docs", "data", "bridgewater_optimal.js")
BIG = 1e4   # weight of one stranded person, far above any arrival minute
EPS = 1e-3  # discourages pointless van movement


def load_runs():
    text = open(RUNS, encoding="utf-8").read()
    return json.loads(text[text.index("{"): text.rindex("}") + 1])


def solve(model, events, horizon, detail=False):
    nodes, roads = model["nodes"], model["roads"]
    n, H = len(nodes), horizon
    occ, cap_ems = model["occupancy"], model["emsCap"]
    beds_per_car_person = (occ - model["tentShare"] * model["tentCap"]) / occ

    # Condition factor per road per minute, and shelter closing minutes.
    factor = np.ones((len(roads), H + 1))
    closes = {}
    for e in sorted(events, key=lambda e: e["t"]):
        if "road" in e:
            factor[e["road"], e["t"]:] = np.minimum(factor[e["road"], e["t"]:], e["f"])
        else:
            closes[e["shelter"]] = min(closes.get(e["shelter"], H + 1), e["t"])

    arcs = []  # (road, from, to, travel)
    for r, (a, b, _, tt) in enumerate(roads):
        tt = max(1, int(tt))
        arcs += [(r, a, b, tt), (r, b, a, tt)]
    shelters = [i for i, nd in enumerate(nodes) if nd["shelter"] >= 0]

    # Variable layout. x[k][d][t]: flow k (0 car people, 1 vans, 2 EMS people)
    # entering arc d at minute t. h[k][i][t]: flow k waiting at i from t to t+1
    # (t = H is what is left at the end). y[k][s][t]: k in {0, 2} delivered at s.
    idx = 0
    X = {}
    for k in range(3):
        for d, (_, _, _, tt) in enumerate(arcs):
            for t in range(0, H - tt + 1):
                X[k, d, t] = idx
                idx += 1
    Hv = {}
    for k in range(3):
        for i in range(n):
            for t in range(H + 1):
                Hv[k, i, t] = idx
                idx += 1
    Y = {}
    for k in (0, 2):
        for s in shelters:
            for t in range(H + 1):
                Y[k, s, t] = idx
                idx += 1
    # Loading: by minute t a zone can have loaded at most emsCap/emsLoad people
    # per van-minute spent there. Lc = passengers loaded so far, Vc = van-minutes so far.
    zones = [i for i, nd in enumerate(nodes) if nd["ems"] > 0]
    Lc, Vc = {}, {}
    for i in zones:
        for t in range(H + 1):
            Lc[i, t] = idx
            Vc[i, t] = idx + 1
            idx += 2
    nv = idx
    c = np.zeros(nv)
    ub = np.full(nv, np.inf)
    for (k, s, t), j in Y.items():
        c[j] = t - BIG
        if t >= closes.get(s, H + 1):
            ub[j] = 0
    for (k, d, t), j in X.items():
        if k == 1:
            c[j] = EPS

    # Flow conservation: arrivals + waiting from t-1 + supply = departures + waiting + delivered.
    rows, cols, vals, rhs = [], [], [], []
    row = 0
    out_arcs = [[] for _ in range(n)]
    in_arcs = [[] for _ in range(n)]
    for d, (_, a, b, tt) in enumerate(arcs):
        out_arcs[a].append(d)
        in_arcs[b].append(d)
    supply = {0: [nd["pop"] - nd["ems"] for nd in nodes], 1: [nd["vans"] for nd in nodes], 2: [nd["ems"] for nd in nodes]}
    for k in range(3):
        for i in range(n):
            for t in range(H + 1):
                for d in out_arcs[i]:
                    if (k, d, t) in X:
                        rows.append(row); cols.append(X[k, d, t]); vals.append(1)
                for d in in_arcs[i]:
                    t0 = t - arcs[d][3]
                    if t0 >= 0 and (k, d, t0) in X:
                        rows.append(row); cols.append(X[k, d, t0]); vals.append(-1)
                rows.append(row); cols.append(Hv[k, i, t]); vals.append(1)
                if t > 0:
                    rows.append(row); cols.append(Hv[k, i, t - 1]); vals.append(-1)
                if (k, i, t) in Y:
                    rows.append(row); cols.append(Y[k, i, t]); vals.append(1)
                rhs.append(supply[k][i] if t == 0 else 0)
                row += 1
    # Lc[i,t] = Lc[i,t-1] + passengers leaving i at t - passengers arriving at t;
    # Vc[i,t] = Vc[i,t-1] + vans that waited at i during the previous minute.
    for i in zones:
        for t in range(H + 1):
            rows.append(row); cols.append(Lc[i, t]); vals.append(1)
            if t > 0:
                rows.append(row); cols.append(Lc[i, t - 1]); vals.append(-1)
            for d in out_arcs[i]:
                if (2, d, t) in X:
                    rows.append(row); cols.append(X[2, d, t]); vals.append(-1)
            for d in in_arcs[i]:
                t0 = t - arcs[d][3]
                if t0 >= 0 and (2, d, t0) in X:
                    rows.append(row); cols.append(X[2, d, t0]); vals.append(1)
            rhs.append(0)
            row += 1
            rows.append(row); cols.append(Vc[i, t]); vals.append(1)
            if t > 0:
                rows += [row, row]; cols += [Vc[i, t - 1], Hv[1, i, t - 1]]; vals += [-1, -1]
            rhs.append(0)
            row += 1
    A_eq = sp.csr_matrix((vals, (rows, cols)), shape=(row, nv))
    b_eq = np.array(rhs, dtype=float)

    # Inequalities: road capacity per minute, passengers need van seats, shelter beds.
    rows, cols, vals, rhs = [], [], [], []
    row = 0
    for r, (_, _, capr, _) in enumerate(roads):
        for t in range(H + 1):
            any_var = False
            for d in (2 * r, 2 * r + 1):
                if (0, d, t) in X:
                    rows += [row, row]; cols += [X[0, d, t], X[1, d, t]]; vals += [1 / occ, 1]
                    any_var = True
            if any_var:
                rhs.append(capr / 60 * factor[r, t])
                row += 1
    for (k, d, t), j in X.items():
        if k == 2:
            rows += [row, row]; cols += [j, X[1, d, t]]; vals += [1, -cap_ems]
            rhs.append(0)
            row += 1
    for s in shelters:
        for t in range(H + 1):
            rows += [row, row]; cols += [Y[0, s, t], Y[2, s, t]]; vals += [beds_per_car_person, 1]
        rhs.append(nodes[s]["shelter"])
        row += 1
    rate = cap_ems / max(1, model["emsLoad"])
    for i in zones:
        for t in range(H + 1):
            rows += [row, row]; cols += [Lc[i, t], Vc[i, t]]; vals += [1, -rate]
            rhs.append(0)
            row += 1
    A_ub = sp.csr_matrix((vals, (rows, cols)), shape=(row, nv))
    b_ub = np.array(rhs, dtype=float)

    lb = np.zeros(nv)
    for j in Lc.values():
        lb[j] = -np.inf  # net loading can dip below zero when passengers are dropped off
    res = linprog(c, A_ub=A_ub, b_ub=b_ub, A_eq=A_eq, b_eq=b_eq, bounds=np.column_stack([lb, ub]), method="highs")
    if res.status != 0:
        raise RuntimeError(res.message)
    v = res.x
    total = sum(nd["pop"] for nd in nodes)
    safe_t = np.zeros(H + 1)
    for (k, s, t), j in Y.items():
        safe_t[t] += v[j]
    delivered = safe_t.sum()
    finish = max([t for t in range(H + 1) if safe_t[t] > 0.5] or [0])
    out = {"stranded": round(total - delivered), "finish": finish}
    if detail:
        # Per-minute series for the replay: people safe, people still at each
        # zone, and vehicles entering each road.
        out["safe"] = [round(x) for x in np.cumsum(safe_t)]
        out["left"] = [[round(v[Hv[0, i, t]] + v[Hv[2, i, t]]) for t in range(H + 1)] if nodes[i]["pop"] else None for i in range(n)]
        flows = []
        for t in range(H + 1):
            f = []
            for d, (r, a, b, tt) in enumerate(arcs):
                if (0, d, t) in X:
                    veh = v[X[0, d, t]] / occ + v[X[1, d, t]]
                    if veh > 0.05:
                        f.append([d // 2, a, round(veh, 2), tt])
            flows.append(f)
        out["flows"] = flows
    return out


def horizon(run):
    # Long enough for the best plan to reach everyone it can; the bound may
    # save people the planners strand, which can take a little longer.
    return min(720, max(run["research"][1], run["perfect"][1], 150) + 120)


def work(args):
    k, model, run, detail = args
    t0 = time.time()
    # Fewest people stranded, then the shortest horizon that still saves that
    # many (bisection): the earliest the last person can possibly be safe.
    best = solve(model, run["events"], horizon(run))
    target, lo, hi = best["stranded"], 0, best["finish"]
    while hi - lo > 1:
        mid = (lo + hi) // 2
        r = solve(model, run["events"], mid)
        if r["stranded"] <= target:
            hi, best = mid, r
        else:
            lo = mid
    res = solve(model, run["events"], hi, detail) if detail else best
    res["finish"] = min(res["finish"], hi)
    print(f"{k:2d} {run['type']:9s} H={horizon(run):3d} optimal stranded {res['stranded']:5d} finish {res['finish']:3d} "
          f"| research {run['research'][0]:5d} {run['research'][1]:3d} ({time.time() - t0:.0f}s)", flush=True)
    return res


def main():
    from multiprocessing import Pool
    R = load_runs()
    t_all = time.time()
    jobs = [(k, R["model"], run, k == R["live"]["test"]) for k, run in enumerate(R["test"])]
    with Pool(min(len(jobs), 12)) as pool:  # each LP needs a few hundred MB
        results = pool.map(work, jobs)
    with open(OUT, "w", encoding="utf-8") as f:
        f.write("window.BRIDGEWATER_OPTIMAL = " + json.dumps(results, separators=(",", ":")) + ";\n")
    print(f"done in {time.time() - t_all:.0f}s -> {OUT}")


if __name__ == "__main__":
    sys.exit(main())
