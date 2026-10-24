# EMS Front End (`FrontEnd/Government`)

AI-assisted (GitHub Copilot). A separate, disconnected site for EMS operators. It shares only the backend API with the Citizen site (no shared code at runtime).

## Files
- `site/index.html` – header, layer toggle panel with legend, full-height map.
- `site/styles.css` – Citizen theme (Nova Scotia navy/blue/yellow) plus dashboard layout.
- `site/config.js` – API base URL, `USE_MOCK_API`, `REFRESH_MS` (15000), `HEAT_OPACITY` (0.45, heatmap transparency), map centre.
- `site/app.js` – data fetching, mock data, layers, refresh loop.
- `serve.js` / `package.json` – zero-dependency static server (same as Citizen, default port **8100**, `.env` loader, key injection into `config.js`).
- `.env` (git-ignored) / `.env.example` – EMS login settings (`EMS_USER`, `EMS_PASSWORD_HASH`, `SESSION_SECRET`, `COOKIE_SECURE`).
- Map: Leaflet 1.9.4 (unpkg) with OpenStreetMap tiles; no API key.

## Algorithm playground
The header's **Algorithm playground** button opens `/playground`, which serves `docs/viewer.html`. When the viewer can reach `GET /api/scenario` it adds a "Live demo" case (the root `input.txt` plus the live incidents, passed to the in-page engine as `events`, the JavaScript twin of `evac --events`) and loads it first; elsewhere it behaves as before.

## Sign-in
`auth.js` checks `EMS_USER` / `EMS_PASSWORD_HASH` (scrypt) and issues a signed session cookie. A **Continue as demo operator** button (`POST /login/demo`) signs in without a password; it is on unless `DEMO_LOGIN=false`, and the server starts with only the demo button when no account is configured. `GET /login/options` tells the login page which methods are on.

## Layers (each toggled by a checkbox, all on by default)
1. **Shelter locations** – blue dot per shelter; click for name and capacity.
2. **Person heatmap** – custom canvas Leaflet layer (`HeatLayer`). Each person is a soft radial blob; alpha is accumulated, then mapped through a blue→red palette. Redrawn on pan/zoom (`moveend`/`zoomend`).
3. **EMS vehicles per node** – circle of `radiusM` around each node plus a centre badge with the vehicle count. Red when the count is 0.
4. **Shelter person count** – label `people/capacity` coloured by fullness (green <50%, yellow 50–85%, red >85%) plus a circle whose area scales with people.

## Data contract (real planner)
`GET {API_BASE_URL}/data` returns the C++ planner's `--json` plan for the root `input.txt` plus the live incidents (`data.js`). Layers are derived from it: shelters and `shelterUsed`, node `population` (heatmap), `emsVehicles` by `home`, `stranded`, and `convoys` legs.

## Live incidents panel
The side panel shows a plan summary (people, finish time, last car / EMS drop-off, convoys, EMS runs, unassigned, shelter shortfall) and a form to report an incident: road condition (Closed / Hazardous 25% / Reduced 50% / Normal), shelter closed, or more people at a town, each at a minute after the order. `POST /api/incidents` re-plans with the incident (rejected if the planner cannot read it) and returns the new plan; incidents can be removed one at a time or cleared. Roads hit by an incident are drawn red (closed) or orange (slowed). The planner's road network is drawn in grey under the other layers.

## Workflow
1. Page loads the plan from `/api/data`, then creates the Leaflet map.
2. `initMap` creates the map, heat overlay and layer arrays, then calls `refresh()` and schedules it every `REFRESH_MS` (plus a **Refresh now** button).
3. `refresh()` fetches all three datasets and calls `render()`, which clears and redraws only the layers whose checkbox is on. Toggling a checkbox re-renders from cached data without a new request.
4. Errors show in the sidebar status; the last good data stays on the map.

## Run
- From the repo root: `npm run start:ems` (port 8100), `npm run start:citizen` (8000, also `npm start`), or `npm run start:all` (both, via `scripts/start-all.js`, cross-platform).
- Or from `FrontEnd/Government`: `npm start`. Override the port with `PORT`; for `start:all` use `PORT_CITIZEN` / `PORT_EMS`.
