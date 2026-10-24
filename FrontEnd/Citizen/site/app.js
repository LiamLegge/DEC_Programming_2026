(() => {
  const cfg = window.APP_CONFIG;
  const $ = (id) => document.getElementById(id);
  const state = { loc: null, nodes: [], idx: 0, map: null, marker: null, line: null, nodeMarkers: [], watchId: null, legs: null, request: null, poll: null, center: null, plan: null, shelterLayer: null };

  const setStatus = (el, msg, err) => { el.textContent = msg; el.classList.toggle("error", !!err); };

  function setLocation(lat, lng, source, moveMap = true) {
    state.loc = { lat, lng };
    $("lat").value = lat.toFixed(6);
    $("lng").value = lng.toFixed(6);
    setStatus($("loc-status"), `Location set (${source}).`);
    $("btn-calc").disabled = false;
    if (state.map && moveMap) {
      state.marker.setLatLng([lat, lng]);
      state.map.setView([lat, lng], Math.max(state.map.getZoom(), 15));
    }
  }

  // Ask for device location automatically on page load; the pin follows it
  function requestDeviceLocation() {
    if (!navigator.geolocation) return setStatus($("loc-status"), "Geolocation not supported. Drop a pin on the map.", true);
    navigator.geolocation.getCurrentPosition(
      (p) => setLocation(p.coords.latitude, p.coords.longitude, "from your device"),
      () => setStatus($("loc-status"), "Location not shared. Search an address or drop a pin on the map.", true),
      { enableHighAccuracy: true, timeout: 15000 }
    );
  }

  // Request node sequence
  async function fetchRoute(loc, carType, preferences) {
    const res = await fetch(`${cfg.API_BASE_URL}/route`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ lat: loc.lat, lng: loc.lng, carType, ...preferences }),
    });
    const result = await res.json();
    if (!res.ok) throw new Error(result.error || `API error ${res.status}`);
    return result;
  };

  $("has-tent").addEventListener("change", () => {
    const enabled = $("has-tent").checked;
    $("tent-count-group").hidden = !enabled;
    $("tent-person-count").disabled = !enabled;
  });

  $("btn-calc").onclick = async () => {
    const openSeats = $("open-seats").valueAsNumber;
    const tentPersonCount = $("tent-person-count").valueAsNumber;
    if (!Number.isInteger(openSeats) || openSeats < 0) {
      $("open-seats").reportValidity();
      return;
    }
    if ($("has-tent").checked && (!Number.isInteger(tentPersonCount) || tentPersonCount < 1)) {
      $("tent-person-count").reportValidity();
      return;
    }
    const preferences = {
      needsShelter: $("needs-shelter").checked,
      hasTent: $("has-tent").checked,
      tentPersonCount: $("has-tent").checked ? tentPersonCount : null,
      openSeats,
    };
    setStatus($("route-status"), "Calculating…");
    state.request = { carType: $("car").value, preferences };
    try {
      await showRoute(await fetchRoute(state.loc, state.request.carType, preferences));
      startTracking();
      startPolling();
    } catch (e) {
      setStatus($("route-status"), `Could not calculate route: ${e.message}`, true);
    }
  };

  async function showRoute(route, changed = false) {
    state.nodes = route.nodes;
    state.idx = 0;
    state.legs = null;
    renderRoute(true);
    state.legs = await fetchRoadLegs(state.nodes);
    renderRoute(true);
    const km = `about ${route.startDistanceKm} km`;
    const plan = route.ems
      ? `Stay where you are: an EMS van is planned to pick you up near ${route.origin} (${km} away) at minute ${route.ems.pickupMin} and bring you to shelter ${route.shelter} by minute ${route.plannedArrivalMin}.`
      : route.origin === route.shelter
        ? `The nearest open shelter is ${route.shelter}, ${km} away. Go there directly.`
        : `Drive ${km} to ${route.origin}, the nearest community with an escape route, then follow it to shelter ${route.shelter} (planned arrival at minute ${route.plannedArrivalMin}).`;
    setStatus($("route-status"), `${changed ? "Your route changed after a new incident. " : ""}${plan} This scenario-wide route is not personalized navigation.`);
  }

  // Operators can report incidents at any time; re-ask the planner and switch if the route changed
  function startPolling() {
    clearInterval(state.poll);
    state.poll = setInterval(async () => {
      loadPlan().catch(() => {});
      if (!state.loc || !state.request) return;
      try {
        const route = await fetchRoute(state.loc, state.request.carType, state.request.preferences);
        const ids = (nodes) => nodes.map((n) => n.id).join(",");
        if (ids(route.nodes) !== ids(state.nodes)) await showRoute(route, true);
      } catch (e) {
        console.warn("Route refresh failed", e);
      }
    }, cfg.ROUTE_REFRESH_MS || 30000);
  }

  // Road geometry from the public OSRM router (OpenStreetMap data, no key): leg i runs from
  // node i to node i+1, starting at the user's own location so their street connects to the
  // planner's network. Legs that fail are drawn straight.
  async function fetchRoadLegs(nodes) {
    if (!state.map || nodes.length < 2) return null;
    const leg = async (a, b) => {
      try {
        const url = `https://router.project-osrm.org/route/v1/driving/${a.lng},${a.lat};${b.lng},${b.lat}?overview=full&geometries=geojson`;
        const response = await fetch(url);
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        const coords = (await response.json()).routes?.[0]?.geometry?.coordinates;
        return coords ? coords.map(([lng, lat]) => ({ lat, lng })) : null;
      } catch (e) {
        console.warn("Road geometry unavailable; drawing a straight line.", e);
        return null;
      }
    };
    const legs = await Promise.all(nodes.slice(1).map((n, i) => leg(nodes[i], n)));
    return legs.map((path, i) => path || [nodes[i], nodes[i + 1]].map((p) => ({ lat: p.lat, lng: p.lng })));
  }

  function routePath() {
    // The line covers only the planner's route; nothing is drawn from the user's own position
    const straight = state.nodes.slice(state.idx).map((p) => ({ lat: p.lat, lng: p.lng }));
    if (!state.legs) return straight;
    const road = state.legs.slice(state.idx).flat();
    return road.length ? road : straight;
  }

  const isShelter = (n) => state.plan?.nodes.some((p) => p.shelter && p.name === n.name);

  function renderNodes() {
    const ol = $("nodes");
    ol.innerHTML = "";
    state.nodes.forEach((n, i) => {
      const li = document.createElement("li");
      li.textContent = n.name || n.id;
      if (isShelter(n)) {
        const tag = document.createElement("span");
        tag.className = "shelter-tag";
        tag.textContent = "Shelter";
        li.append(" ", tag);
      }
      if (i < state.idx) li.className = "done";
      else if (i === state.idx) li.className = "current";
      ol.appendChild(li);
    });
  }

  function nodeIcon(i) {
    const last = i === state.nodes.length - 1;
    const done = i < state.idx;
    const color = done ? "#8a8f98" : last ? "#1a7f37" : i === state.idx ? "#d97706" : "#0a5eb0";
    return L.divIcon({ className: "route-node", html: `<span style="background:${color}">${i + 1}</span>`, iconSize: null });
  }

  // ---------- Shelters: always on the map, so people can see where they are ----------
  const HOUSE = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12 3 2 12h3v8h5v-6h4v6h5v-8h3L12 3Z"/></svg>';
  function renderShelters() {
    if (!state.map || !state.plan) return;
    state.shelterLayer.clearLayers();
    const plan = state.plan;
    plan.nodes.forEach((n, id) => {
      if (!n.shelter || !Number.isFinite(n.lat) || !Number.isFinite(n.lon)) return;
      const closed = n.closedFrom >= 0;
      const places = n.capacity + n.tents * plan.tents.capacity;
      L.marker([n.lat, n.lon], {
        icon: L.divIcon({ className: `shelter-icon${closed ? " closed" : ""}`, html: `<span>${HOUSE}</span><b>${esc(n.name)}</b>`, iconSize: null }),
        title: `Shelter: ${n.name}`,
        zIndexOffset: 500,
      }).bindPopup(`<strong>Shelter: ${esc(n.name)}</strong><br>${closed
        ? `Closed to new arrivals from minute ${n.closedFrom}`
        : `Open · ${places.toLocaleString()} places (${plan.shelterUsed[id].toLocaleString()} assigned by the plan)`}`)
        .addTo(state.shelterLayer);
    });
  }
  const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

  async function loadPlan() {
    const response = await fetch(`${cfg.API_BASE_URL}/data`);
    if (!response.ok) throw new Error(`Data API error ${response.status}`);
    state.plan = await response.json();
    renderShelters();
    return state.plan;
  }

  function renderRoute(fit = false) {
    renderNodes();
    if (!state.map) return;
    if (state.line) state.line.remove();
    state.nodeMarkers.forEach((m) => m.remove());
    const path = routePath();
    state.line = L.polyline(path, { color: "#0a5eb0", weight: 5 }).addTo(state.map);
    state.nodeMarkers = state.nodes.map((n, i) => L.marker([n.lat, n.lng], { icon: nodeIcon(i), title: n.name || n.id, zIndexOffset: 1000 + i })
      .addTo(state.map));
    if (fit && path.length) state.map.fitBounds(path.map((p) => [p.lat, p.lng]), { padding: [40, 40] });
  }

  // Advance when the user reaches the next node
  function distM(a, b) {
    const R = 6371000, rad = Math.PI / 180;
    const dLat = (b.lat - a.lat) * rad, dLng = (b.lng - a.lng) * rad;
    const h = Math.sin(dLat / 2) ** 2 + Math.cos(a.lat * rad) * Math.cos(b.lat * rad) * Math.sin(dLng / 2) ** 2;
    return 2 * R * Math.asin(Math.sqrt(h));
  }

  function startTracking() {
    if (!navigator.geolocation) return;
    if (state.watchId !== null) navigator.geolocation.clearWatch(state.watchId);
    state.watchId = navigator.geolocation.watchPosition((p) => {
      state.loc = { lat: p.coords.latitude, lng: p.coords.longitude };
      const target = state.nodes[state.idx];
      if (target && distM(state.loc, target) <= cfg.ARRIVAL_RADIUS_M) {
        state.idx++;
        if (state.idx >= state.nodes.length) {
          setStatus($("route-status"), "You have reached the safe zone.");
          navigator.geolocation.clearWatch(state.watchId);
        }
      }
      renderRoute();
    }, null, { enableHighAccuracy: true });
  }

  // Address search with OpenStreetMap's Nominatim geocoder (no key; runs only when asked)
  async function searchAddress() {
    const q = $("search").value.trim();
    if (!q) return;
    const box = $("search-results");
    box.innerHTML = "<li>Searching…</li>";
    try {
      const c = state.center;
      const params = new URLSearchParams({ format: "json", limit: "5", q });
      if (c) params.set("viewbox", `${c.lng - 1},${c.lat + 0.7},${c.lng + 1},${c.lat - 0.7}`);
      const response = await fetch(`https://nominatim.openstreetmap.org/search?${params}`, { headers: { "Accept-Language": "en" } });
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      const results = await response.json();
      box.innerHTML = "";
      if (!results.length) box.innerHTML = "<li>No matches. Try the town list or drop a pin.</li>";
      for (const r of results) {
        const li = document.createElement("li");
        const b = document.createElement("button");
        b.type = "button";
        b.textContent = r.display_name;
        b.onclick = () => { box.innerHTML = ""; placePin(Number(r.lat), Number(r.lon), "from search"); };
        li.appendChild(b);
        box.appendChild(li);
      }
    } catch (e) {
      box.innerHTML = "";
      const li = document.createElement("li");
      li.textContent = `Search unavailable (${e.message}). Use the town list or drop a pin.`;
      box.appendChild(li);
    }
  }
  $("btn-search").onclick = searchAddress;
  $("search").addEventListener("keydown", (e) => { if (e.key === "Enter") { e.preventDefault(); searchAddress(); } });

  function placePin(lat, lng, source) {
    if (state.marker) state.marker.setOpacity(1);
    setLocation(lat, lng, source);
  }

  // Map (Leaflet + OpenStreetMap tiles; no API key needed): pin, click-to-drop, town list
  function initMap(center) {
    if (typeof L === "undefined") {
      $("map").innerHTML = '<p class="map-fallback">The map library could not be loaded (offline?). Choose your town from the list instead.</p>';
      return;
    }
    $("map").innerHTML = "";
    const start = state.loc || center;
    state.map = L.map("map").setView([start.lat, start.lng], state.loc ? 15 : 11);
    L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
      maxZoom: 19,
      attribution: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a> contributors',
    }).addTo(state.map);
    state.shelterLayer = L.layerGroup().addTo(state.map);
    state.marker = L.marker([start.lat, start.lng], { draggable: true, opacity: state.loc ? 1 : 0, title: "Your location", zIndexOffset: 2000 }).addTo(state.map);
    state.map.on("click", (e) => { state.marker.setLatLng(e.latlng); placePin(e.latlng.lat, e.latlng.lng, "pin dropped"); });
    state.marker.on("dragend", () => { const p = state.marker.getLatLng(); placePin(p.lat, p.lng, "pin moved"); });
  }

  // One load of the plan gives the map centre and the town list
  (async () => {
    try {
      const plan = await loadPlan();
      state.center = plan.mapCenter;
      const towns = plan.nodes.filter((n) => Number.isFinite(n.lat) && Number.isFinite(n.lon))
        .sort((a, b) => a.name.localeCompare(b.name));
      for (const town of towns) {
        const option = document.createElement("option");
        option.value = `${town.lat},${town.lon}`;
        option.textContent = town.shelter ? `${town.name} (shelter)` : town.name;
        option.dataset.name = town.name;
        $("town").appendChild(option);
      }
      $("town").addEventListener("change", () => {
        if (!$("town").value) return;
        const [lat, lng] = $("town").value.split(",").map(Number);
        placePin(lat, lng, `centre of ${$("town").selectedOptions[0].dataset.name}`);
      });
      initMap(plan.mapCenter);
      renderShelters();
    } catch (error) {
      setStatus($("loc-status"), `Could not load location data: ${error.message}`, true);
      $("map").innerHTML = '<p class="map-fallback">Location data could not be loaded. Check that the site server is running.</p>';
    }
  })();
  requestDeviceLocation();
})();
