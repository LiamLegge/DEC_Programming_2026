# EMS Front End (`FrontEnd/Government`)

AI-assisted (GitHub Copilot). A separate, disconnected site for EMS operators. It shares only the backend API with the Citizen site (no shared code at runtime).

## Files
- `site/index.html` – header, layer toggle panel with legend, full-height map.
- `site/styles.css` – Citizen theme (Nova Scotia navy/blue/yellow) plus dashboard layout.
- `site/config.js` – API base URL, `USE_MOCK_API`, `REFRESH_MS` (15000), `HEAT_OPACITY` (0.45, heatmap transparency), map centre. The Google key is injected from `.env` by `serve.js`.
- `site/app.js` – data fetching, mock data, layers, refresh loop.
- `serve.js` / `package.json` – zero-dependency static server (same as Citizen, default port **8100**, `.env` loader, key injection into `config.js`).
- `.env` (git-ignored) / `.env.example` – `GOOGLE_MAPS_API_KEY`.

## Layers (each toggled by a checkbox, all on by default)
1. **Shelter locations** – blue dot per shelter; click for name and capacity.
2. **Person heatmap** – custom canvas `OverlayView` (Google's `HeatmapLayer` is deprecated/removed). Each person is a soft radial blob; alpha is accumulated, then mapped through a blue→red palette. Redrawn on pan/zoom (`draw`/`idle`).
3. **EMS vehicles per node** – circle of `radiusM` around each node plus a centre badge with the vehicle count. Red when the count is 0.
4. **Shelter person count** – label `people/capacity` coloured by fullness (green <50%, yellow 50–85%, red >85%) plus a circle whose area scales with people.

## Data contract (to be adapted to the real API)
`GET {API_BASE_URL}/shelters` → `[{id,name,lat,lng,capacity,occupancy}]`
`GET {API_BASE_URL}/people` → `[{lat,lng}]`
`GET {API_BASE_URL}/nodes` → `[{id,name,lat,lng,radiusM,emsVehicles}]`
With `USE_MOCK_API: true`, `mockAll()` generates a Halifax scenario with small random drift on each poll. Only `fetchAll()` needs changing when the real API arrives.

## Workflow
1. Page loads Google Maps with the key from `.env`.
2. `initMap` creates the map, heat overlay and layer arrays, then calls `refresh()` and schedules it every `REFRESH_MS` (plus a **Refresh now** button).
3. `refresh()` fetches all three datasets and calls `render()`, which clears and redraws only the layers whose checkbox is on. Toggling a checkbox re-renders from cached data without a new request.
4. Errors show in the sidebar status; the last good data stays on the map.

## Run
- From the repo root: `npm run start:ems` (port 8100), `npm run start:citizen` (8000, also `npm start`), or `npm run start:all` (both, via `scripts/start-all.js`, cross-platform).
- Or from `FrontEnd/Government`: `npm start`. Override the port with `PORT`; for `start:all` use `PORT_CITIZEN` / `PORT_EMS`.
- Restrict the API key in Google Cloud to `http://localhost:*` and the Maps JavaScript API.
