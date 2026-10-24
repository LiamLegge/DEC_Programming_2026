# DEC 2026 Evacuation Planner (C++)

Reads an organizer scenario `.txt`, plans an evacuation that respects road and
shelter capacities, reacts to events (road closures/reductions, shelter
closures, added population), and writes a routing report `.txt`. Residents
with a car drive themselves; the rest are picked up by EMS vans stationed at
the shelters.

## Build

```bash
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build
```

or directly:

```bash
g++ -std=c++17 -O2 -static -o evac.exe src/*.cpp
```

`-static` matters on this machine: without it the exe can load Git for
Windows' `libstdc++-6.dll` and crash on startup.

## Run

```bash
./evac.exe scenarios/initial.txt
```

Writes `scenarios/initial_report.txt` (and prints it). Options:

| Flag | Effect |
|---|---|
| `-o file.txt` | Output path |
| `--foresight` | Plan with every future event known at t=0 (default is reactive) |
| `--bpr` | Congestion delay: travel time = t0·(1 + 0.15·(v/c)⁴) using last hour's load |
| `--json plan.json` | Also write the plan as JSON, for replay in the viewer |

## Explainer and live viewer

Open [docs/viewer.html](docs/viewer.html) in a browser (no server needed). It
compares the candidate algorithms and their trade-offs, walks through this
implementation, and has an interactive viewer that runs the planner, animates
convoys and road load over time, and steps through every CCRP decision. The
viewer's planner is a JavaScript port of `src/*.cpp`; it produces the same
plans and report text as `evac.exe` for all the bundled scenarios and option
combinations. It can also replay a `plan.json` exported by the C++ program.

## Architecture

```
src/model.h      Scenario, Road, Event data types
src/parser.*     Tolerant .txt reader (keys, ROADS table, events in comments or an EVENTS: block)
src/planner.*    EMS dispatch + CCRP car routing over 1-minute capacity slots, event replanning
src/maxflow.*    Dinic max-flow / min-cut: bottleneck roads; car, EMS-run and EMS-fleet lower bounds
src/report.*     Report: assignments, events, capacity checks, critical roads, assumptions, JSON export
src/main.cpp     CLI
```

**Road capacity.** Capacity × condition is spread over each hour in 1-minute
slots. In any minute a road used in one direction gives that direction 100%;
used in both directions, each direction gets 50% (the halves add up to the
full slot).

**EMS (planned first, so it gets road capacity first).** Each zone's people
split into car drivers (`CAR_ACCESS`, default 85%) and an EMS request (the
rest, rounded up). Every shelter open at the start has
`EMS_VEHICLES_PER_SHELTER` vans (default 2) of `EMS_VEHICLE_CAPACITY` seats
(default 10). Repeatedly: the van free soonest drives empty to the waiting
group it can reach earliest, loads for `EMS_LOAD_TIME` minutes (default 5), and
drives to the earliest-reachable shelter with room.

**Cars (CCRP, Lu/George/Shekhar 2005).** Repeatedly: for every car group
still waiting, run a time-dependent Dijkstra to the earliest-reachable open
shelter with room (vehicles may wait for road space); pick the group that
arrives soonest; send as many vehicles as the tightest slot on the path and
the shelter allow; reserve that capacity. Capacity can never be exceeded by
construction, and the report re-verifies it.

**Events (reactive mode).** At event time T the change is applied, every trip
leg that hasn't started by T is cancelled, and those vehicles are re-planned
from wherever they are at T (U-turns included). Vehicles already on a road
finish it. A van heading to a pickup turns back and its people wait again; a
van with passengers aboard keeps them and is re-routed to a shelter. Re-planning
order: loaded vans, then EMS dispatch, then cars.

**Lower bound.** Max-flow on car traffic (super-source → zones, roads both
ways at effective capacity, open shelters → super-sink) gives the bottleneck
and `cars / max flow`. The bound is the largest of that, the longest car trip,
the longest single EMS run, and total EMS van-minutes ÷ number of vans. On the
initial scenario the plan finishes at 149 min against a bound of 145.5.

## Input format handled

Everything in Appendix A.1/A.2, plus:

- List values that wrap onto the next line after a trailing comma
- Zone names like `ADDED_ZONE_G` (→ `G`); unlisted nodes are added with a note
- Conditions `Normal`, `Reduced`, `Hazardous`, `Closed`, or any `NN%`
- Events from `# DYNAMIC EVENTS AT T=30 MINS:` comment lines, or an explicit block:
  ```
  EVENTS:
  20, Shelter A closes
  40, Population at D increases by 100
  60, Road B-C changes to Normal
  ```
- Optional `IDEAL_EVACUATION_TIME`, `CLOSED_SHELTERS`, `EVACUATION_POPULATION`
- Team assumptions as keys (defaults in brackets): `CAR_ACCESS` [85%],
  `EMS_VEHICLES_PER_SHELTER` [2], `EMS_VEHICLE_CAPACITY` [10], `EMS_LOAD_TIME` [5]

Anything the parser had to guess is listed under **INPUT NOTES** in the report.

## Assumptions (also printed in each report)

- Occupancy from the file (2.5 in the samples), rounded up to whole vehicles per zone
- 85% of residents drive; 15% (rounded up) wait for EMS, which gets road priority
- 2 EMS vans × 10 seats at each shelter open at the start; 5 min to load; one pickup per run
- All roads are two-way: 100% one way, 50% each way in minutes used both ways
- Residents at a shelter node shelter in place, up to its capacity (no EMS needed)
- Shelters can be filled to 100%
- Condition reduces capacity only, not speed (unless `--bpr`)
- In the A.2 file, roads are listed in their post-event state, so a road whose
  event sets it to the condition it's already listed with is assumed Normal before T

## Known limitations / ideas for improvement

- CCRP is greedy, so it's not guaranteed optimal; compare against the printed lower bound
- Routes fragment into many small groups. A post-pass could merge them into
  cleaner instructions for officials
- No intersection/node capacity; waiting at a node is unlimited
- Reactive mode re-plans all unstarted legs, even ones the event didn't affect
- Zones with no road at all (G in A.2) are reported as stranded
- EMS vans make one pickup per run; multi-stop runs could help small groups
- The direction rule flips per minute; real contraflow would switch less often
