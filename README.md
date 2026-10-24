# DEC 2026 Evacuation Planner (C++)

Reads an organizer scenario `.txt`, plans an evacuation that respects road and
shelter capacities, reacts to events (road closures/reductions, shelter
closures, added population), and writes a routing report `.txt`.

Scenario story: everyone is alerted by phone at t=0 and reports their
situation in an app. Riders are matched to spare seats, so cars leave full
(6 people); 85% of residents leave by car and the rest are picked up by EMS
vans. 10% of cars carry a 4-person tent, so the app tells each shelter how
many places it really needs. The report ends with **preventative measures**:
which zones are vulnerable and what to do before the next emergency.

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
| `--simulate N` | Also run N randomized disasters of each type and write `<scenario>_disasters.txt` |
| `--seed S` | Seed for the simulation (default 2026); same seed = same disasters, in C++ and the viewer |
| `--types LIST` | Disaster types to simulate, e.g. `wildfire,flood` (default: all three) |
| `--risk-aware` | Learn risk from simulated disasters, tune weights, test on held-out disasters (`<scenario>_riskaware.txt`), and plan with the weights if they generalise |
| `--learn-runs N`, `--tune-runs N`, `--test-runs N` | Runs per disaster type for each stage (30, 15, 30) |

## Disaster simulator (plan before it happens)

```bash
./evac.exe scenarios/input.txt --simulate 50
```

Runs many randomized wildfires, floods and hurricanes on the same network and
writes a pre-disaster action plan. Disasters spread over the road network
itself (free-flow travel time from a random epicentre, scaled 0..1), so they
work on files with or without coordinates:

- **Wildfire**: spreads from a random point at a random speed until contained;
  smoke makes roads Hazardous ahead of the front, the fire closes roads and
  shelters it reaches.
- **Flood**: water rises around a random low point; roads inside are Reduced,
  then patchily Closed (more likely near the centre); nearby shelters may close.
- **Hurricane**: rain bands reduce roads everywhere, landfall makes nearby
  roads Hazardous, debris closes random roads, some shelters lose power.

Each run is planned exactly like a live emergency (reactive by default) and
graded zone by zone with the advisor. The report gives, per disaster type, the
finish time (mean and 90th percentile), how often people are stranded, roads
closed and shelters lost; per zone, how often it strands people, gets cut to
one exit or none, and its 90% finish time; shelters at risk (with the backup
places needed if one is lost); the roads closed most often; and a ranked
action plan (early-evacuation triggers, one-way operation, long-term roads).
The top zones' "station EMS vans here" action is tested by re-running the same
disasters with the vans in place. The worst run of each type is listed with
its seed and can be replayed in the viewer.

## Risk-aware mode (the greedy planner learns from disasters)

```bash
./evac.exe scenarios/input.txt --risk-aware
```

The plain planner always takes the earliest arrival. Risk-aware mode learns
from simulated disasters and adds three penalties to its choices (capacity
limits are unchanged; with all weights 0 it is exactly the plain planner):

- **Route choice**: each road adds *route weight × its closure probability*
  minutes to a route's cost.
- **Shelter choice**: a destination adds *shelter weight × its loss probability*.
- **EMS priority**: a waiting group counts as *EMS weight × its zone
  vulnerability* minutes closer, so vulnerable zones are served first.

Three disjoint seed sets keep it honest: **learn** (seed + 101) estimates the
probabilities with the plain planner; **tune** (seed + 202) picks the weights by
coordinate search over {0, 5, 10, 20, 40}, minimising *mean stranded people +
0.1 × mean finish minutes*; **test** (seed, the same disasters as
`--simulate`) compares plain vs risk-aware on disasters never used for
learning or tuning, plus the plain scenario as given (the cost of caution).
The weights are only used if they also win on the test set.

Results with the default 30/15/30 runs per type:

| Scenario | Weights (route, shelter, EMS) | Held-out stranded (mean) | Held-out finish | Plain scenario |
|---|---|---|---|---|
| initial | 5, 0, 5 | 188.7 → 179.2 | 142.0 → 141.7 | 149 → 149 min |
| dynamic | 5, 0, 5 | 471.2 → 462.2 | 138.6 → 138.8 | 161 → 161 min |
| town sample (before the population/capacity update) | 20, 0, 0 | 3.0 → 1.9 | 69.6 → 75.6 | 67 → 74 min |
| stress | rejected | 211.8 → 211.9 | 125.7 → 125.7 | plain kept |

## Explainer and live viewer

Open [docs/viewer.html](docs/viewer.html) in a browser (no server needed). It
compares the candidate algorithms and their trade-offs, walks through this
implementation, has a disaster simulator section (same results as
`--simulate`, with "replay worst run"), and has an interactive viewer that runs the planner, animates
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
src/advisor.*    Preventative measures: per-zone risk, tested recommendations (what-if re-runs)
src/simulate.*   Disaster simulator: wildfire/flood/hurricane templates, Monte Carlo runs, action plan
src/risk.*       Risk-aware mode: learn road/shelter/zone risk, tune weights, held-out evaluation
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

**Oversubscribed shelters.** EMS gets priority on the *roads*, but not on
scarce *beds*. At the start of each planning round (t = 0 and after each event)
the planner compares the people still needing a place with the free beds plus
the tents waiting cars carry. If demand is larger, places are shared in
proportion to need: with B free beds, k = EMS demand / car demand and r tent
places per car evacuee, EMS may fill k·B / (k + 1 − r) beds and car evacuees
get the rest plus the tents they bring (tents only exist for cars that get
in). A final EMS pass hands on any places nobody else could use. The report
prints a SHELTER SHORTFALL line and a network-level preventative action.
Example: the updated town file has 174,444 people for 4,321 beds; 5,105 are
sheltered (4,416 by car, 689 by EMS, matching EMS's 15% share of demand)
instead of every bed going to EMS.

**Tents.** `TENT_CAR_SHARE` (10%) of all cars, rounded down and split across
zones by largest remainder, carry a `TENT_CAPACITY` (4) person tent. A tent is
pitched at the shelter its car reaches and adds 4 places there, so a shelter
can take more people than its bed count.

**Preventative measures (advisor).** For every zone people leave from:
independent exit routes (edge-disjoint paths to an open shelter, before and
after events), the zone's own throughput, when its last car and last EMS
drop-off arrive, average car wait, and minutes its roads ran two-way. Zones
are graded HIGH (people stranded, one exit, or on the plan's critical path),
MEDIUM (two exits, long waits, slow clearance) or LOW. Recommendations are
tested by re-running the planner, e.g. "station 2 EMS vans in D: whole
evacuation 161 -> 116 min". Vans stationed in a zone don't drive in against
outbound traffic, so its exits can run one-way at 100%.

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
- Team assumptions as keys (defaults in brackets): `CAR_OCCUPANCY` [6],
  `CAR_ACCESS` [85%], `TENT_CAR_SHARE` [10%], `TENT_CAPACITY` [4],
  `EMS_VEHICLES_PER_SHELTER` [2], `EMS_VEHICLE_CAPACITY` [10], `EMS_LOAD_TIME` [5],
  `EMS_STATIONED` (e.g. `D:2`, vans based in a zone). The file's
  `VEHICLE_OCCUPANCY` is noted but replaced by `CAR_OCCUPANCY`.
- **Town-generator files** (`scenarios/input.txt` from `getTown.js` on the `datainput`
  branch): towns with coordinates, shelter capacity and Evacuation/Safe status,
  plus routes with driving distance, travel time and access type. Evacuation
  towns are population nodes (shelter unused); Safe towns are open shelters.
  Until the generator outputs them, population defaults to the town's shelter
  capacity and road capacity to the access type (Highway 1800, Side road 800,
  Trail 300 veh/hr); a `capacity` line on a route overrides it. Both
  placeholders are flagged under INPUT NOTES.

Anything the parser had to guess is listed under **INPUT NOTES** in the report.

## Assumptions (also printed in each report)

- 6 people per car (riders matched in the app), rounded up to whole cars per zone
- 10% of cars carry a 4-person tent, adding 4 places at the shelter they reach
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
