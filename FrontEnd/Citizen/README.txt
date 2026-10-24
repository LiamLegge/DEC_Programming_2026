The citizen site reads the current scenario plan from the C++ evacuation
planner. It requests a location from the browser (or accepts a manually
dropped map pin), finds the nearest planner node, and displays a convoy route
already assigned from the closest evacuation zone.

The route is part of the scenario-wide plan; vehicle type, tent, and spare-seat
preferences are not personalized by the current planner. The map uses Leaflet
with OpenStreetMap tiles, Nominatim for address search and the public OSRM
router for road shapes, so no API key is needed.

Run from the repository root with `npm start` for the citizen site or
`npm run start:all` for both sites. The server uses EVAC_BINARY when configured,
an existing build/evac executable when present, or compiles the planner with
g++ on startup. The planner reads the root input.txt scenario.
