(() => {
  const cfg = window.APP_CONFIG;
  const $ = (id) => document.getElementById(id);
  const state = { map: null, data: null, layers: {}, timer: null };

  // ---------- Data ----------
  // Real API (to be adapted): GET /shelters, /people, /nodes
  //   shelters: [{id, name, lat, lng, capacity, occupancy}]
  //   people:   [{lat, lng}]
  //   nodes:    [{id, name, lat, lng, radiusM, emsVehicles}]
  async function fetchAll() {
    if (cfg.USE_MOCK_API) return mockAll();
    const get = async (p) => {
      const r = await fetch(`${cfg.API_BASE_URL}/${p}`);
      if (!r.ok) throw new Error(`${p}: HTTP ${r.status}`);
      return r.json();
    };
    const [shelters, people, nodes] = await Promise.all([get("shelters"), get("people"), get("nodes")]);
    return { shelters, people, nodes };
  }

  // Deterministic base scenario around Halifax with small random drift per refresh
  const BASE = {
    shelters: [
      ["Halifax Forum", 44.6560, -63.6050, 400, 310],
      ["Scotiabank Centre", 44.6469, -63.5733, 600, 150],
      ["Dartmouth Sportsplex", 44.6845, -63.5660, 350, 330],
      ["Bayers Lake Rec Centre", 44.6330, -63.6650, 250, 40],
      ["Cole Harbour Place", 44.6730, -63.4750, 300, 210],
      ["Sackville Sports Stadium", 44.7650, -63.6840, 280, 270],
    ],
    nodes: [
      ["Downtown", 44.6488, -63.5752, 1500, 6],
      ["North End", 44.6620, -63.6000, 1400, 3],
      ["Dartmouth Centre", 44.6660, -63.5670, 1600, 2],
      ["Bayers Lake", 44.6330, -63.6600, 1800, 0],
      ["Cole Harbour", 44.6730, -63.4800, 2000, 1],
      ["Bedford", 44.7300, -63.6600, 2200, 4],
    ],
    hotspots: [[44.6488, -63.5752, 900], [44.6660, -63.5670, 500], [44.6620, -63.6000, 600], [44.6730, -63.4800, 300], [44.7300, -63.6600, 250]],
  };
  const rnd = (a, b) => a + Math.random() * (b - a);
  const gauss = () => (Math.random() + Math.random() + Math.random() - 1.5) / 1.5;

  function mockAll() {
    const shelters = BASE.shelters.map(([name, lat, lng, capacity, occ], i) => ({
      id: `S${i + 1}`, name, lat, lng, capacity,
      occupancy: Math.max(0, Math.min(capacity, Math.round(occ + rnd(-10, 10)))),
    }));
    const nodes = BASE.nodes.map(([name, lat, lng, radiusM, v], i) => ({
      id: `N${i + 1}`, name, lat, lng, radiusM,
      emsVehicles: Math.max(0, v + Math.round(rnd(-1, 1))),
    }));
    const people = [];
    for (const [lat, lng, n] of BASE.hotspots) {
      for (let i = 0; i < n; i++) people.push({ lat: lat + gauss() * 0.012, lng: lng + gauss() * 0.018 });
    }
    return new Promise((r) => setTimeout(() => r({ shelters, people, nodes }), 200));
  }

  // ---------- Heatmap (custom canvas overlay; Google's HeatmapLayer is deprecated/removed) ----------
  const PALETTE = (() => {
    const c = document.createElement("canvas");
    c.width = 1; c.height = 256;
    const g = c.getContext("2d");
    const grad = g.createLinearGradient(0, 0, 0, 256);
    [[0, "rgba(0,0,255,0)"], [0.2, "rgba(0,0,255,.7)"], [0.4, "rgba(0,255,255,.8)"], [0.6, "rgba(0,255,0,.85)"], [0.8, "rgba(255,255,0,.9)"], [1, "rgba(255,0,0,.95)"]]
      .forEach(([o, col]) => grad.addColorStop(o, col));
    g.fillStyle = grad;
    g.fillRect(0, 0, 1, 256);
    return g.getImageData(0, 0, 1, 256).data;
  })();

  function makeHeatOverlay(map) {
    class Heat extends google.maps.OverlayView {
      constructor() { super(); this.points = []; this.canvas = document.createElement("canvas"); this.canvas.style.position = "absolute"; this.canvas.style.pointerEvents = "none"; this.canvas.style.opacity = cfg.HEAT_OPACITY; }
      onAdd() { this.getPanes().overlayLayer.appendChild(this.canvas); }
      onRemove() { this.canvas.remove(); }
      setPoints(p) { this.points = p; if (this.getProjection()) this.draw(); }
      draw() {
        const proj = this.getProjection(), b = map.getBounds();
        if (!proj || !b) return;
        const sw = proj.fromLatLngToDivPixel(b.getSouthWest()), ne = proj.fromLatLngToDivPixel(b.getNorthEast());
        const w = Math.max(1, Math.round(ne.x - sw.x)), h = Math.max(1, Math.round(sw.y - ne.y));
        const cv = this.canvas;
        cv.style.left = `${sw.x}px`; cv.style.top = `${ne.y}px`;
        cv.width = w; cv.height = h;
        const g = cv.getContext("2d");
        g.clearRect(0, 0, w, h);
        const radius = Math.max(12, Math.min(40, 6 + map.getZoom() * 2));
        for (const p of this.points) {
          const px = proj.fromLatLngToDivPixel(new google.maps.LatLng(p.lat, p.lng));
          const x = px.x - sw.x, y = px.y - ne.y;
          if (x < -radius || y < -radius || x > w + radius || y > h + radius) continue;
          const rg = g.createRadialGradient(x, y, 0, x, y, radius);
          rg.addColorStop(0, "rgba(0,0,0,0.12)");
          rg.addColorStop(1, "rgba(0,0,0,0)");
          g.fillStyle = rg;
          g.fillRect(x - radius, y - radius, radius * 2, radius * 2);
        }
        const img = g.getImageData(0, 0, w, h), d = img.data;
        for (let i = 0; i < d.length; i += 4) {
          const a = d[i + 3];
          if (!a) continue;
          const o = Math.min(255, a * 3) * 4;
          d[i] = PALETTE[o]; d[i + 1] = PALETTE[o + 1]; d[i + 2] = PALETTE[o + 2]; d[i + 3] = PALETTE[o + 3];
        }
        g.putImageData(img, 0, 0);
      }
    }
    const h = new Heat();
    h.setMap(map);
    return h;
  }

  // ---------- Layers ----------
  const fullnessColor = (f) => (f > 0.85 ? "#c62828" : f >= 0.5 ? "#ffc20e" : "#2e7d32");
  const clear = (arr) => { arr.forEach((o) => o.setMap(null)); arr.length = 0; };

  function render() {
    const { shelters, people, nodes } = state.data;
    const L = state.layers;
    const vis = (id) => $(id).checked;

    clear(L.shelters); clear(L.count); clear(L.ems);

    if (vis("L-shelters")) {
      for (const s of shelters) {
        const m = new google.maps.Marker({
          map: state.map, position: s, title: s.name,
          icon: { path: google.maps.SymbolPath.CIRCLE, scale: 8, fillColor: "#0a5eb0", fillOpacity: 1, strokeColor: "#fff", strokeWeight: 2 },
        });
        m.addListener("click", () => info(m, `<strong>${esc(s.name)}</strong><br>Capacity ${s.capacity}`));
        L.shelters.push(m);
      }
    }

    if (vis("L-count")) {
      const maxOcc = Math.max(1, ...shelters.map((s) => s.occupancy));
      for (const s of shelters) {
        const f = s.capacity ? s.occupancy / s.capacity : 0;
        const color = fullnessColor(f);
        L.count.push(new google.maps.Circle({
          map: state.map, center: s, radius: 150 + 650 * Math.sqrt(s.occupancy / maxOcc),
          fillColor: color, fillOpacity: 0.35, strokeColor: color, strokeWeight: 2, clickable: false,
        }));
        const m = new google.maps.Marker({
          map: state.map, position: s, title: `${s.name}: ${s.occupancy}/${s.capacity}`,
          icon: { path: "M -34 -11 H 34 V 11 H -34 Z", fillColor: color, fillOpacity: 1, strokeColor: "#222", strokeWeight: 1, scale: 1, labelOrigin: new google.maps.Point(0, 0) },
          label: { text: `${s.occupancy}/${s.capacity}`, color: f >= 0.5 && f <= 0.85 ? "#000" : "#fff", fontWeight: "700", fontSize: "12px" },
          zIndex: 5,
        });
        m.addListener("click", () => info(m, `<strong>${esc(s.name)}</strong><br>${s.occupancy} of ${s.capacity} people (${Math.round(f * 100)}%)`));
        L.count.push(m);
      }
    }

    if (vis("L-ems")) {
      for (const n of nodes) {
        const color = n.emsVehicles === 0 ? "#c62828" : "#0a5eb0";
        L.ems.push(new google.maps.Circle({
          map: state.map, center: n, radius: n.radiusM,
          fillColor: color, fillOpacity: 0.12, strokeColor: color, strokeWeight: 2, clickable: false,
        }));
        const m = new google.maps.Marker({
          map: state.map, position: n, title: `${n.name}: ${n.emsVehicles} EMS vehicles`,
          icon: { path: google.maps.SymbolPath.CIRCLE, scale: 14, fillColor: color, fillOpacity: 1, strokeColor: "#fff", strokeWeight: 2 },
          label: { text: String(n.emsVehicles), color: "#fff", fontWeight: "700" },
        });
        m.addListener("click", () => info(m, `<strong>${esc(n.name)}</strong><br>${n.emsVehicles} EMS vehicle(s) in node area`));
        L.ems.push(m);
      }
    }

    L.heat.setPoints(vis("L-heat") ? people : []);
  }

  const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  function info(anchor, html) {
    state.iw.setContent(html);
    state.iw.open({ map: state.map, anchor });
  }

  // ---------- Refresh loop ----------
  async function refresh() {
    try {
      state.data = await fetchAll();
      render();
      const t = new Date().toLocaleTimeString();
      $("updated").textContent = `Updated ${t} (every ${cfg.REFRESH_MS / 1000}s)`;
      $("status").textContent = "";
      $("status").classList.remove("error");
    } catch (e) {
      $("status").textContent = `Could not refresh data: ${e.message}`;
      $("status").classList.add("error");
    }
  }

  window.initMap = () => {
    $("map").innerHTML = "";
    state.map = new google.maps.Map($("map"), { center: cfg.MAP_CENTER, zoom: 11, streetViewControl: false });
    state.iw = new google.maps.InfoWindow();
    state.layers = { shelters: [], count: [], ems: [], heat: makeHeatOverlay(state.map) };
    ["L-shelters", "L-heat", "L-ems", "L-count"].forEach((id) => $(id).addEventListener("change", () => state.data && render()));
    $("btn-refresh").onclick = refresh;
    state.map.addListener("idle", () => state.layers.heat.draw());
    refresh();
    state.timer = setInterval(refresh, cfg.REFRESH_MS);
  };

  window.gm_authFailure = () => {
    $("map").innerHTML = '<p class="map-fallback">Google rejected the API key. Check <code>GOOGLE_MAPS_API_KEY</code> in <code>.env</code> and that Maps JavaScript API is enabled, then restart.</p>';
  };

  if (cfg.GOOGLE_MAPS_API_KEY) {
    const s = document.createElement("script");
    s.src = `https://maps.googleapis.com/maps/api/js?key=${encodeURIComponent(cfg.GOOGLE_MAPS_API_KEY)}&loading=async&callback=initMap`;
    s.async = true;
    document.head.appendChild(s);
  } else {
    $("map").innerHTML = '<p class="map-fallback">No Google Maps API key. Copy <code>.env.example</code> to <code>.env</code>, set <code>GOOGLE_MAPS_API_KEY</code> and restart <code>npm start</code>.</p>';
  }
})();
