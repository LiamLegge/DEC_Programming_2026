# DEC 2026 Evacuation Planner (C++)

Reads an organizer scenario `.txt`, plans an evacuation that respects road and
shelter capacities, reacts to events (road closures/reductions, shelter
closures, added population), and writes a routing report `.txt`.
By default, 10% of evacuees own a four-person tent; those tents increase the
capacity of the shelter their owners reach.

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
| `--shared-capacity` | Both directions of a road share one capacity (default: each direction gets full capacity) |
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
src/planner.*    CCRP routing over 1-minute capacity slots + event replanning
src/maxflow.*    Dinic max-flow / min-cut: bottleneck roads and a lower bound on completion time
src/report.*     Report: assignments, events, capacity checks, critical roads, assumptions, JSON export
src/main.cpp     CLI
```

**Planner (CCRP, Lu/George/Shekhar 2005).** Each road direction admits
`capacity × condition / 60` vehicles per minute. Repeatedly: for every group
still waiting, run a time-dependent Dijkstra to the earliest-reachable open
shelter with room (vehicles may wait for road space); pick the group that
arrives soonest; send as many vehicles as the tightest slot on the path and
the shelter allow; reserve that capacity. Capacity can never be exceeded by
construction, and the report re-verifies it.

Tent owners are counted as 10% of the cumulative evacuee population, rounded
down; initial owners are apportioned across zones, and later population events
receive the corresponding increase. Each owner contributes four shelter places
at the shelter they reach, with the owner included in those four places. The
max-flow bottleneck estimate continues to use the listed shelter capacities.

**Events (reactive mode).** At event time T the change is applied, every trip
leg that hasn't started by T is cancelled, and those vehicles are re-planned
from wherever they are at T (U-turns included). Vehicles already on a road
finish it.

**Max-flow.** Super-source → zones, roads both ways at effective capacity,
open shelters → super-sink. The min cut is the network bottleneck, and
`vehicles / max flow` plus the longest shortest trip give a lower bound to
compare the plan against.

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

Anything the parser had to guess is listed under **INPUT NOTES** in the report.

## Assumptions (also printed in each report)

- Occupancy from the file (2.5 in the samples), rounded up to whole vehicles per zone
- 10% of evacuees own a four-person tent; each tent adds four places at its owner's shelter
- Roads are two-way; each direction has the full listed capacity (`--shared-capacity` to change)
- Residents at a shelter node shelter in place, up to its capacity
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
