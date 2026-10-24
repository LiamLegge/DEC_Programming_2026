# DEC 2026 Evacuation Planner

Routes residents to shelters over a road network with hard capacity limits,
re-plans when roads or shelters fail mid-evacuation, and sends EMS vans for
people without a ride. Open **[docs/viewer.html](docs/viewer.html)** in a
browser (no server needed) for the playground, test cases, assumptions and
gaps. Its planner is a line-for-line port of `src/` and gives identical results.

## Build and run

```bash
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build
./build/evac.exe scenarios/initial.txt
```

or `g++ -std=c++17 -O2 -static -o evac.exe src/*.cpp`. (`-static` avoids
loading Git for Windows' mismatched `libstdc++-6.dll`.) The report is written
to `scenarios/initial_report.txt`.

| Option | Effect |
|---|---|
| `-o file.txt` | Report path |
| `--events FILE` | Add live incidents, one per line: `30 \| road \| A-B \| Closed`, `30 \| shelter \| Name \| closed`, `30 \| people \| Town \| 200` |
| `--json plan.json` | Also write the plan as JSON (the viewer can load it) |
| `--foresight` | Know every event at the start instead of reacting when it happens |
| `--bpr` | Roads slow down as they fill |
| `--simulate N` | Run N random wildfires, floods and hurricanes each → `<scenario>_disasters.txt` |
| `--risk-aware` | Learn road/shelter/zone risk from simulated disasters → `<scenario>_riskaware.txt` |
| `--seed S`, `--types LIST`, `--learn-runs N`, `--tune-runs N`, `--test-runs N` | Simulation settings |

## Presentation demo (Bridgewater, NS)

**[docs/demo.html](docs/demo.html)** is the presentation: intro, a map fly-in
to Bridgewater, research mode over simulated disasters, a live replay of the
same wildfire under three planners (react only / with research / perfect
information) and the assumptions. Arrow keys or click to advance. It needs
internet for map tiles; serve `docs/` (`python -m http.server --directory docs`)
so its data files load.

The data is rebuilt in two steps:

| Step | Command | Writes |
|---|---|---|
| Scenario from census, OSM and REMO data | `python tools/build_bridgewater.py` | `scenarios/bridgewater/`, `docs/data/bridgewater_geo.js` |
| Research, suggestions, held-out test, replay (~2 min) | build and run `tools/demo_export.cpp` (command at the top of the file) with `8 3` | `docs/data/bridgewater_runs.js` |

## Web front ends

Run `npm start` for the citizen route finder, `npm run start:ems` for the
authenticated operations dashboard, or `npm run start:all` for both. Each
server runs the planner on the root `input.txt` scenario and serves its JSON
plan to the browser; the dashboard displays the planner's population,
shelter assignments, EMS positions, stranded groups, and convoy routes.

**Signing in to the EMS dashboard.** The login page has a **Continue as demo
operator** button, so the dashboard opens without a password for demos; it
works even with no `FrontEnd/Government/.env`. For a real operator account,
copy `.env.example` to `.env`, set `EMS_USER`, and set `EMS_PASSWORD_HASH`
from `node FrontEnd/Government/hash-password.js <password>`. Set
`DEMO_LOGIN=false` to remove the demo button and require the password.

**Live incidents.** EMS operators report road closures or slowdowns, shelter
closures and extra people from the dashboard. Each incident is checked by
re-running the planner with `--events` (a bad one is rejected), then saved to
`live/events.txt` (git-ignored). Both servers re-plan whenever that file or
`input.txt` changes, so the citizen site picks up the new plan too.

**Algorithm playground.** The dashboard's **Algorithm playground** button
opens `docs/viewer.html` at `/playground`. Its first scenario, "Live demo", is
the same `input.txt` plus the incidents reported on the dashboard, and the page
re-runs the planner in the browser (a JavaScript port that gives identical
plans and reports to `evac --events`). Press **Replay decisions** to step
through every CCRP choice and re-plan, or **Play** to animate the evacuation.
Pick "Live demo" again after reporting an incident to reload it.

**Citizen routes.** Any location (device GPS, a searched address, a dropped
pin or a picked town) is linked to the closest community that already has a
planned escape route, or to an open shelter if one is closer. The route starts
at the user's location, follows real roads to that community, then follows the
planner's convoy route to its shelter. All shelters are always on the map (green
house icons, grey and crossed out when closed) and are labelled in the route
list and town picker. With "No vehicle", it shows the EMS pickup the
planner scheduled for that zone (pickup minute, shelter, arrival). An open
route re-checks every 30 s and switches if an incident changed it. People can
also pick their community from a list instead of sharing their location. It does
not recalculate the plan for individual vehicle, tent or seat preferences.

| Endpoint | Site | Purpose |
|---|---|---|
| `GET /api/scenario` | both | The scenario file text and live incidents (used by the playground) |
| `GET /playground` | EMS only | The algorithm playground on the live data |
| `GET /api/data` | both | Current plan (`evac --json` output plus `incidents`, `report`, `mapCenter`) |
| `POST /api/route` | both | `{lat, lng, carType, ...}` → node sequence, shelter, arrival (and `ems` pickup) |
| `POST /api/incidents` | EMS only | `{minute, kind: road\|shelter\|people, target, value}` → re-planned plan |
| `DELETE /api/incidents/:i`, `DELETE /api/incidents` | EMS only | Remove one incident, or clear all |

**Maps need no API key.** Both sites use [Leaflet](https://leafletjs.com/)
with OpenStreetMap tiles. The citizen site searches addresses with
OpenStreetMap's Nominatim and draws road shapes with the public OSRM router,
including the first leg from the user's location (so that location is sent to
OSRM, as it would be to Google); legs it cannot route are drawn straight. These free
public services are fine for a demo; a real deployment would host its own tile,
geocoding and routing servers.

The servers use `EVAC_BINARY` if set, else `build/evac(.exe)` if it is newer
than `src/`, else they compile the C++ planner with `g++` on startup.
`LIVE_EVENTS` overrides the incidents file path.

## Test cases

`scenarios/` holds the case files (`initial`, `dynamic`, `stress`) and an
earlier town-generator run (`input.txt`). The root `input.txt` is the newest
generator output used by the front ends; the planner reads it too
(`evac input.txt`: 3,109 people, 25 one-way links, all safe in 486 min). `scenarios/cases/` holds variations that
each change one thing:

| Case | What it tests | Result |
|---|---|---|
| `cd-closed` | Road C-D lost before anyone leaves | all safe, 183 min |
| `flash` | Two roads fail mid-run, one reopens | all safe, 162 min |
| `b-closed` | Shelter B lost: every zone gets the same share of places | 972 not reached; each zone 55–62% safe |
| `no-ems` | No EMS fleet | 255 not reached |
| `big-fleet` | Double EMS fleet | all safe, 88 min |
| `all-drive` | Everyone has a ride | all safe, 38 min |
| `half-full` | 2.5 people per car (no ride matching) | all safe, 149 min |
| `no-tents` | Shelter beds only | all safe, 149 min |
| `stationed` | 2 EMS vans based in zone D (dynamic scenario) | 116 min (was 161) |

Every report checks the hard constraints (no road over capacity, no closed road
used, no shelter over capacity); all cases pass. The viewer runs the same
cases live and lets you change any assumption with sliders.

## How it works

1. **Parse** a case file or a town-generator file (`src/parser.cpp`).
2. **Plan** with a greedy Capacity Constrained Route Planner (CCRP, Lu, George
   & Shekhar 2005) over 1-minute road slots (`src/planner.cpp`): EMS vans
   first, then car groups, always routing whoever can reach a shelter earliest.
   On an event, unstarted trip legs are cancelled and re-planned.
3. **Bound** the result with max-flow and EMS fleet bounds (`src/maxflow.cpp`).
4. **Advise**: grade each zone and test recommendations by re-planning (`src/advisor.cpp`).
5. **Report** (`src/report.cpp`). Optional: disaster simulation
   (`src/simulate.cpp`) and risk-aware weights (`src/risk.cpp`).

## Assumptions

Values marked with a key can be changed in a scenario file (or with the
viewer's sliders).

**People and vehicles**
- Everyone is alerted by phone at t = 0 and reports their situation in an app.
- Riders are matched to spare seats, so cars leave full: 6 people (`CAR_OCCUPANCY`), replacing the file's 2.5.
- 85% of residents get a ride (`CAR_ACCESS`); the rest (rounded up per zone) wait for EMS.
- Residents at an open shelter stay there.

**Roads and time**
- Listed capacity is the road's total. In any minute, one-way traffic gets 100%; two-way traffic 50% each way.
- Conditions scale capacity: Normal 100%, Reduced 50%, Hazardous 25%, Closed 0%. Speed is unchanged unless `--bpr`.
- Capacity is spread over 1-minute slots; vehicles may wait at a node for road space.
- Vehicles already on a road when it closes finish it; loaded EMS vans are re-routed.

**EMS**
- 2 vans per shelter open at the start (`EMS_VEHICLES_PER_SHELTER`), 10 seats (`EMS_VEHICLE_CAPACITY`), 5 min to load (`EMS_LOAD_TIME`); `EMS_STATIONED: D:2` bases vans in a zone.
- EMS is planned before cars (road priority); the van free soonest serves the nearest waiting group; one pickup per run.

**Shelters and tents**
- Shelters fill to 100% of beds. 10% of cars carry a 4-person tent (`TENT_CAR_SHARE`, `TENT_CAPACITY`), adding places where they arrive.
- When people outnumber places, every zone gets the same share of its people (car evacuees and EMS alike); unused places are passed on.
- A closing shelter keeps the people inside and those on their final road.

**Events, data, simulation**
- Events are learned when they happen (reactive); `--foresight` knows them in advance.
- The case's dynamic file lists roads in their after-event state; a road listed with its event's condition is assumed Normal before the event.
- Town files: Evacuation or Unsafe towns are zones, Safe towns are shelters; links marked `Bidirectional: false` are one-way; hours are converted to minutes; missing population/capacity fall back to flagged placeholders.
- Disasters spread along the road network from a random start; their parameters are modelling choices. Risk-aware weights are kept only if they win on held-out disasters.

## Gaps and limitations

| Area | Gap | Impact | What would fix it |
|---|---|---|---|
| Model | Fair sharing under a shortage costs time: EMS must reach distant zones (`b-closed`: EMS done at 465 min, was 272) | Medium | Tunable fairness weight; stage distant pickups earlier |
| Model | Greedy, not optimal; the bound is loose once shelters fail | Medium | Small time-expanded LP on test files |
| Model | One pickup per EMS run | Medium | Multi-stop runs |
| Model | Road direction can switch every minute | Medium | Fixed one-way windows (contraflow) |
| Model | Unlimited queues at intersections; re-planning reshuffles unaffected trips | Low | Node limits; release only affected trips |
| Data | Town file: 174,444 people vs 4,321 beds; road capacities 14–156 veh/h | High | Real capacities from the data source |
| Data | Random road access types; minutes rounding; uncalibrated disasters | Medium | OpenStreetMap road classes; hazard maps |
| Validation | Not compared with a real evacuation (parity tests only prove C++ = browser) | Medium | Replay a documented event, e.g. the 2023 Tantallon fire |
