(() => {
  const cfg = window.APP_CONFIG;
  const $ = (id) => document.getElementById(id);
  const state = { loc: null, nodes: [], idx: 0, map: null, marker: null, line: null, nodeMarkers: [], watchId: null };

  const setStatus = (el, msg, err) => { el.textContent = msg; el.classList.toggle("error", !!err); };

  function setLocation(lat, lng, source, moveMap = true) {
    state.loc = { lat, lng };
    $("lat").value = lat.toFixed(6);
    $("lng").value = lng.toFixed(6);
    setStatus($("loc-status"), `Location set (${source}).`);
    $("btn-calc").disabled = false;
    if (state.map && moveMap) {
      const pos = { lat, lng };
      state.marker.setPosition(pos);
      state.map.panTo(pos);
      if (state.map.getZoom() < 15) state.map.setZoom(15);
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
      body: JSON.stringify({
        lat: loc.lat,
        lng: loc.lng,
        carType,
        ...preferences,
        musterPoint: preferences.openSeats > 0 ? loc : null,
      }),
    });
    if (!res.ok) throw new Error(`API error ${res.status}`);
    const nodes = (await res.json()).nodes; // [{id, name, lat, lng}]
    return preferences.openSeats > 0
      ? [{ id: "muster-point", name: "Your muster point", ...loc }, ...nodes]
      : nodes;
  }

  $("btn-calc").onclick = async () => {
    const tentPersonCount = $("tent-person-count").valueAsNumber;
    const openSeats = $("open-seats").valueAsNumber;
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
    try {
      state.nodes = await fetchRoute(state.loc, $("car").value, preferences);
      state.idx = 0;
      renderRoute(true);
      setStatus($("route-status"), `Route found: ${state.nodes.length} nodes.`);
      startTracking();
    } catch (e) {
      setStatus($("route-status"), `Could not calculate route: ${e.message}`, true);
    }
  };

  $("has-tent").addEventListener("change", () => {
    const enabled = $("has-tent").checked;
    const group = $("tent-count-group");
    const count = $("tent-person-count");
    group.hidden = !enabled;
    count.disabled = !enabled;
    count.required = enabled;
  });

  function renderNodes() {
    const ol = $("nodes");
    ol.innerHTML = "";
    state.nodes.forEach((n, i) => {
      const li = document.createElement("li");
      li.textContent = n.name || n.id;
      if (i < state.idx) li.className = "done";
      else if (i === state.idx) li.className = "current";
      ol.appendChild(li);
    });
  }

  function nodeIcon(i) {
    const last = i === state.nodes.length - 1;
    const done = i < state.idx;
    return {
      path: google.maps.SymbolPath.CIRCLE,
      scale: 13,
      fillColor: done ? "#8a8f98" : last ? "#1a7f37" : i === state.idx ? "#d97706" : "#0a5eb0",
      fillOpacity: 1,
      strokeColor: "#ffffff",
      strokeWeight: 2,
    };
  }

  function renderRoute(fit = false) {
    renderNodes();
    if (!state.map) return;
    if (state.line) state.line.setMap(null);
    state.nodeMarkers.forEach((m) => m.setMap(null));
    state.nodeMarkers = [];
    const path = [state.loc, ...state.nodes.slice(state.idx)].map((p) => ({ lat: p.lat, lng: p.lng }));
    state.line = new google.maps.Polyline({ map: state.map, path, strokeColor: "#0a5eb0", strokeWeight: 5 });
    state.nodeMarkers = state.nodes.map((n, i) => new google.maps.Marker({
      map: state.map,
      position: { lat: n.lat, lng: n.lng },
      title: n.name || n.id,
      icon: nodeIcon(i),
      label: { text: String(i + 1), color: "#ffffff", fontWeight: "bold" },
      zIndex: 10 + i,
    }));
    if (fit) {
      const bounds = new google.maps.LatLngBounds();
      path.forEach((p) => bounds.extend(p));
      state.map.fitBounds(bounds, 60);
    }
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

  // Google Maps: pin, click-to-drop and place search
  const KEY_STORE = "gmapsKey";
  const getKey = () => cfg.GOOGLE_MAPS_API_KEY || localStorage.getItem(KEY_STORE) || "";

  // Places API (New) autocomplete element replaces the plain search input
  async function setupSearch(place) {
    try {
      await google.maps.importLibrary("places");
      const old = $("search");
      const el = new google.maps.places.PlaceAutocompleteElement({});
      el.id = "search";
      old.replaceWith(el);
      const onSelect = async (ev) => {
        const p = ev.placePrediction ? ev.placePrediction.toPlace() : ev.place;
        await p.fetchFields({ fields: ["location"] });
        if (!p.location) return;
        place(p.location, "from search");
        state.map.panTo(p.location);
        state.map.setZoom(16);
      };
      el.addEventListener("gmp-select", onSelect);
      el.addEventListener("gmp-placeselect", onSelect);
    } catch (e) {
      $("search").placeholder = "Search unavailable: enable Places API (New)";
      console.error(e);
    }
  }

  window.initMap = async () => {
    $("map").innerHTML = "";
    $("keybox").hidden = true;
    let start = state.loc;
    if (!start) {
      try {
        const response = await fetch(`${cfg.API_BASE_URL}/data`);
        if (!response.ok) throw new Error(`Data API error ${response.status}`);
        start = (await response.json()).mapCenter;
      } catch (error) {
        setStatus($("loc-status"), `Could not load location data: ${error.message}`, true);
        $("map").innerHTML = '<p class="map-fallback">Location data could not be loaded. Check that the site server is running.</p>';
        return;
      }
    }
    state.map = new google.maps.Map($("map"), { center: start, zoom: state.loc ? 15 : 12 });
    state.marker = new google.maps.Marker({ map: state.map, position: start, draggable: true, visible: !!state.loc });
    const place = (latLng, src) => { state.marker.setVisible(true); state.marker.setPosition(latLng); setLocation(latLng.lat(), latLng.lng(), src, false); };
    state.map.addListener("click", (e) => place(e.latLng, "pin dropped"));
    state.marker.addListener("dragend", (e) => place(e.latLng, "pin moved"));

    setupSearch(place);
  };

  // Invalid key / disabled API
  window.gm_authFailure = () => {
    localStorage.removeItem(KEY_STORE);
    $("map").innerHTML = '<p class="map-fallback">Google rejected the API key. Check it and that Maps JavaScript API and Places API are enabled.</p>';
    $("keybox").hidden = false;
  };

  function loadMaps(key) {
    const s = document.createElement("script");
    s.src = `https://maps.googleapis.com/maps/api/js?key=${encodeURIComponent(key)}&loading=async&callback=initMap`;
    s.async = true;
    document.head.appendChild(s);
  }

  $("btn-key").onclick = () => {
    const k = $("keyinput").value.trim();
    if (!k) return;
    localStorage.setItem(KEY_STORE, k);
    $("keybox").hidden = true;
    loadMaps(k);
  };

  if (getKey()) loadMaps(getKey());
  else $("keybox").hidden = false;
  requestDeviceLocation();
})();
