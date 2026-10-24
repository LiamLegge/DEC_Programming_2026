# Citizen Front End (`FrontEnd/Citizen/site`)

AI-assisted (GitHub Copilot). Static web app for the public to get an evacuation node sequence.

## Files
- `index.html` – page structure, Nova Scotia–style header (navy, yellow accent), banner, two cards.
- `styles.css` – theme variables (navy `#003c71`, blue `#0a5eb0`, yellow `#ffc20e`, light blue/grey). Palette and icons are approximations (inline SVG), not copied assets.
- `config.js` – API base URL, arrival radius.
- `app.js` – all logic, no build step or dependencies.

## Architecture
Plain HTML/CSS/JS served over HTTPS (geolocation requires it). A single `state` object holds location, node list, current index and map objects. The map is Leaflet with OpenStreetMap tiles (no API key); if the library cannot load, the town list and node list still work.

## Workflow
1. On page load the browser's native permission prompt for location is triggered automatically (`requestDeviceLocation`).
2. If allowed, the pin moves to the device position and the lat/lng fields (read-only) update. If denied, the user searches an address (Nominatim), picks a town, or clicks the map / drags the pin.
3. Any pin change calls `setLocation`, which stores the coordinates and enables **Calculate path**. There is no separate confirm step; the pin position is used directly.
4. User selects vehicle type. `fetchRoute` POSTs `{lat, lng, carType, ...preferences}` to `{API_BASE_URL}/route`, which answers from the live planner with `{nodes:[{id,name,lat,lng}], origin, shelter, plannedArrivalMin}`. With "No vehicle" the answer also has `ems: {pickupMin, vehicle}` and the page says to wait for the EMS van. Every 30 s the page asks again and redraws if an incident changed the route. A "choose your community" list also sets the location, so the page works without a Maps key.
5. Nodes render as an ordered list (current highlighted, passed struck through) and as a polyline on the map.
6. `watchPosition` tracks the user; within `ARRIVAL_RADIUS_M` (haversine) of the current node the index advances and the route redraws. The final node shows a safe-zone message.

## Map, search and road shapes (no API key)
- **Map:** Leaflet 1.9.4 from unpkg with OpenStreetMap tiles. Click the map or drag the pin to set a location.
- **Search:** typing an address and pressing Search (or Enter) asks OpenStreetMap's Nominatim geocoder, biased to the scenario area, and lists up to five matches to pick from. It runs only on request, as Nominatim's usage policy asks.
- **Linking to the network:** `/api/route` links the location to the closest community with a planned route (a convoy, or an EMS pickup with "No vehicle"), or to an open shelter if closer, and returns `startCommunity` and `startDistanceKm`. The route's first node is always "Your location" (or the muster point).
- **Road shapes:** each leg, including the first one from the user's location, is fetched from the public OSRM router (`router.project-osrm.org`), so the user's coordinates are sent there. A failed leg is drawn straight.
- **Shelters:** every shelter is drawn as a green house icon with its name (grey and crossed out once closed), with a popup for places and planned arrivals; shelters are tagged in the route list and marked "(shelter)" in the town picker. A legend sits under the map. Shelters refresh with the 30 s route check.
- These are free public services suited to a demo; a real deployment would host its own tiles, geocoder and router.

## Run (Windows, macOS, Linux)
Requires Node.js 16+. From `FrontEnd/Citizen`:

    npm start

Opens a server at http://localhost:8000 (override with `PORT`; Windows cmd: `set PORT=3000 && npm start`, PowerShell: `$env:PORT=3000; npm start`). localhost is allowed for geolocation without HTTPS.

`npm start` / `npm run start:citizen` also work from the repo root (see `ems-frontend.md` for `start:ems` and `start:all`).

## Launcher: `serve.js` + `package.json`
`package.json` defines `npm start` -> `node serve.js`. `serve.js` is a zero-dependency static file server using only Node built-ins (`http`, `fs`, `path`), so no `npm install` is needed. It serves `site/`, maps `/` to `index.html`, sets MIME types, and rejects paths that resolve outside `site/`. Paths use `path.join`/`path.sep`, so it behaves the same on Windows and POSIX.
