# Citizen Front End (`FrontEnd/Citizen/site`)

AI-assisted (GitHub Copilot). Static web app for the public to get an evacuation node sequence.

## Files
- `index.html` – page structure, Nova Scotia–style header (navy, yellow accent), banner, two cards.
- `styles.css` – theme variables (navy `#003c71`, blue `#0a5eb0`, yellow `#ffc20e`, light blue/grey). Palette and icons are approximations (inline SVG), not copied assets.
- `config.js` – Optional Google Maps key, API base URL, mock toggle, arrival radius.
- `app.js` – all logic, no build step or dependencies.

## Architecture
Plain HTML/CSS/JS served over HTTPS (geolocation requires it). A single `state` object holds location, node list, current index and map objects. Google Maps loads only if a key is set; otherwise manual coordinates + node list still work.

## Workflow
1. On page load the browser's native permission prompt for location is triggered automatically (`requestDeviceLocation`).
2. If allowed, the pin moves to the device position and the lat/lng fields (read-only) update. If denied, the user searches an address (Places API (New) `PlaceAutocompleteElement`) or clicks the map / drags the pin.
3. Any pin change calls `setLocation`, which stores the coordinates and enables **Calculate path**. There is no separate confirm step; the pin position is used directly.
4. User selects vehicle type. `fetchRoute` POSTs `{lat, lng, carType}` to `{API_BASE_URL}/route`, expecting `{nodes:[{id,name,lat,lng}]}`. With `USE_MOCK_API: true` it returns fake nodes.
5. Nodes render as an ordered list (current highlighted, passed struck through) and as a polyline on the map.
6. `watchPosition` tracks the user; within `ARRIVAL_RADIUS_M` (haversine) of the current node the index advances and the route redraws. The final node shows a safe-zone message.

## Google Maps API key via `.env`
Copy `FrontEnd/Citizen/.env.example` to `FrontEnd/Citizen/.env` and set `GOOGLE_MAPS_API_KEY=...`. `.env` is git-ignored. `serve.js` loads it at startup (small built-in parser) and appends the key to the served `config.js`, so the browser gets it as `APP_CONFIG.GOOGLE_MAPS_API_KEY` and the prompt box is skipped. Restart `npm start` after editing. Note the key is visible to anyone using the page (inherent to the Maps JS API), so restrict it in Google Cloud by HTTP referrer (e.g. `http://localhost:*`) and to Maps JavaScript + Places APIs.

## Fallback: in-page key prompt
Pin, click-to-drop and search all need a key with **Maps JavaScript API** and **Places API (New)** enabled (the legacy Places API is not available to new projects and produces "This page can't load Google Maps correctly"). If none is in `config.js` or `localStorage` (`gmapsKey`), an in-page box asks for one, saves it in the browser and loads the map. `gm_authFailure` clears a rejected key and re-prompts. Without a key there is no way to set a location.

## Run (Windows, macOS, Linux)
Requires Node.js 16+. From `FrontEnd/Citizen`:

    npm start

Opens a server at http://localhost:8000 (override with `PORT`; Windows cmd: `set PORT=3000 && npm start`, PowerShell: `$env:PORT=3000; npm start`). localhost is allowed for geolocation without HTTPS.

`npm start` / `npm run start:citizen` also work from the repo root (see `ems-frontend.md` for `start:ems` and `start:all`).

## Launcher: `serve.js` + `package.json`
`package.json` defines `npm start` -> `node serve.js`. `serve.js` is a zero-dependency static file server using only Node built-ins (`http`, `fs`, `path`), so no `npm install` is needed. It serves `site/`, maps `/` to `index.html`, sets MIME types, and rejects paths that resolve outside `site/`. Paths use `path.join`/`path.sep`, so it behaves the same on Windows and POSIX.
