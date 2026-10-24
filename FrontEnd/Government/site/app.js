(() => {
  const cfg = window.APP_CONFIG;
  const $ = (id) => document.getElementById(id);
  const state = { map: null, data: null, layers: {}, timer: null, fitted: false };

  // ---------- Data ----------
  async function api(path, options = {}) {
    const response = await fetch(`${cfg.API_BASE_URL}${path}`, options);
    if (response.status === 401) {
      window.location.href = "/login"; // session expired
      throw new Error("Login required");
    }
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || `HTTP ${response.status}`);
    return result;
  }
  const fetchAll = () => api("/data");
  const sendJson = (method, path, body) => api(path, {
    method,
    headers: { "Content-Type": "application/json" },
    body: body === undefined ? undefined : JSON.stringify(body),
  });

  // ---------- Heatmap (canvas layer: soft blobs per town, mapped through a blue→red palette) ----------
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

  const HeatLayer = L.Layer.extend({
    initialize() { this.points = []; },
    onAdd(map) {
      this.canvas = L.DomUtil.create("canvas", "heat-canvas");
      this.canvas.style.opacity = cfg.HEAT_OPACITY;
      map.getPanes().overlayPane.appendChild(this.canvas);
      map.on("moveend zoomend resize", this.draw, this);
      this.draw();
    },
    onRemove(map) {
      this.canvas.remove();
      map.off("moveend zoomend resize", this.draw, this);
    },
    setPoints(p) { this.points = p; if (this._map) this.draw(); },
    draw() {
      const map = this._map, size = map.getSize(), cv = this.canvas;
      L.DomUtil.setPosition(cv, map.containerPointToLayerPoint([0, 0]));
      cv.width = size.x; cv.height = size.y;
      const g = cv.getContext("2d");
      g.clearRect(0, 0, size.x, size.y);
      if (!this.points.length) return;
      const maxPopulation = Math.max(1, ...this.points.map((point) => point.population));
      const baseRadius = Math.max(12, Math.min(40, 6 + map.getZoom() * 2));
      for (const p of this.points) {
        const { x, y } = map.latLngToContainerPoint([p.lat, p.lng]);
        const intensity = Math.sqrt(p.population / maxPopulation);
        const radius = baseRadius * (0.65 + intensity * 0.65);
        if (x < -radius || y < -radius || x > size.x + radius || y > size.y + radius) continue;
        const rg = g.createRadialGradient(x, y, 0, x, y, radius);
        rg.addColorStop(0, `rgba(0,0,0,${0.04 + intensity * 0.12})`);
        rg.addColorStop(1, "rgba(0,0,0,0)");
        g.fillStyle = rg;
        g.fillRect(x - radius, y - radius, radius * 2, radius * 2);
      }
      const img = g.getImageData(0, 0, size.x, size.y), d = img.data;
      for (let i = 0; i < d.length; i += 4) {
        const a = d[i + 3];
        if (!a) continue;
        const o = Math.min(255, a * 3) * 4;
        d[i] = PALETTE[o]; d[i + 1] = PALETTE[o + 1]; d[i + 2] = PALETTE[o + 2]; d[i + 3] = PALETTE[o + 3];
      }
      g.putImageData(img, 0, 0);
    },
  });

  // ---------- Layers ----------
  const HOUSE = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12 3 2 12h3v8h5v-6h4v6h5v-8h3L12 3Z"/></svg>';
  const fullnessColor = (f) => (f > 0.85 ? "#c62828" : f >= 0.5 ? "#ffc20e" : "#2e7d32");
  const dot = (latlng, color, radius) => L.circleMarker(latlng, { radius, color: "#fff", weight: 2, fillColor: color, fillOpacity: 1 });
  const badge = (latlng, html, className) => L.marker(latlng, { icon: L.divIcon({ className, html, iconSize: null }) });

  function render() {
    renderPanel();
    if (state.map) renderMap();
  }

  function renderMap() {
    const nodes = state.data.nodes.map((node, id) => ({ ...node, id, lng: node.lon }));
    const at = (n) => [n.lat, n.lng];
    const located = (n) => n && Number.isFinite(n.lat) && Number.isFinite(n.lng);
    const shelters = nodes.filter((node) => node.shelter && located(node)).map((node) => ({
      ...node,
      occupancy: state.data.shelterUsed[node.id] || 0,
      effectiveCapacity: node.capacity + node.tents * state.data.tents.capacity,
    }));
    const people = nodes.filter((node) => node.population > 0 && located(node));
    const emsByNode = new Map();
    for (const vehicle of state.data.emsVehicles) {
      emsByNode.set(vehicle.home, (emsByNode.get(vehicle.home) || 0) + vehicle.number);
    }
    const emsNodes = nodes.filter(located).map((node) => ({ ...node, emsVehicles: emsByNode.get(node.id) || 0 }));
    const rescueByNode = new Map();
    for (const item of state.data.stranded) {
      rescueByNode.set(item.node, (rescueByNode.get(item.node) || 0) + item.people);
    }
    const rescue = [...rescueByNode].map(([id, people]) => ({ ...nodes[id], people })).filter(located);
    const layers = state.layers;
    const vis = (id) => $(id).checked;

    Object.values(layers).forEach((layer) => layer.clearLayers && layer.clearLayers());

    // The planner's road network, so incidents and routes have context
    for (const road of state.data.roads) {
      if (!located(nodes[road.a]) || !located(nodes[road.b])) continue;
      L.polyline([at(nodes[road.a]), at(nodes[road.b])], { color: "#6b7280", weight: 1.5, opacity: 0.45, interactive: false })
        .addTo(layers.roads);
    }

    // Roads hit by an incident are always drawn, so operators see what they reported
    for (const incident of state.data.incidents.filter((i) => i.kind === "road")) {
      const road = state.data.roads.find((r) => r.id === incident.target || `${nodes[r.b].name}-${nodes[r.a].name}` === incident.target);
      if (!road || !located(nodes[road.a]) || !located(nodes[road.b])) continue;
      const closed = /closed/i.test(incident.value), reopened = /normal/i.test(incident.value);
      if (reopened) continue;
      L.polyline([at(nodes[road.a]), at(nodes[road.b])], { color: closed ? "#c62828" : "#ef6c00", weight: 6, opacity: 0.9, dashArray: closed ? "8 6" : null })
        .bindPopup(`<strong>${esc(road.id)}</strong><br>${esc(incident.value)} from minute ${incident.minute}`)
        .addTo(layers.incidents);
    }

    if (vis("L-routes")) {
      for (const convoy of state.data.convoys) {
        const path = [convoy.origin, ...convoy.legs.map((leg) => leg[2])].map((id) => nodes[id]).filter(located).map(at);
        if (path.length < 2) continue;
        L.polyline(path, { color: "#0a5eb0", weight: 3, opacity: 0.35, interactive: false }).addTo(layers.routes);
      }
    }

    if (vis("L-shelters")) {
      for (const s of shelters) {
        const closed = s.closedFrom >= 0;
        L.marker(at(s), {
          icon: L.divIcon({ className: `shelter-icon${closed ? " closed" : ""}`, html: `<span>${HOUSE}</span><b>${esc(s.name)}</b>`, iconSize: null }),
          title: `Shelter: ${s.name}`,
          zIndexOffset: 500,
        }).bindPopup(`<strong>Shelter: ${esc(s.name)}</strong><br>Capacity ${s.capacity}${s.tents ? ` + ${s.tents} tents` : ""}<br>${closed ? `Closed to new arrivals from minute ${s.closedFrom}` : "Open"}`)
          .addTo(layers.shelters);
      }
    }

    if (vis("L-count")) {
      const maxOcc = Math.max(1, ...shelters.map((s) => s.occupancy));
      for (const s of shelters) {
        const f = s.effectiveCapacity ? s.occupancy / s.effectiveCapacity : 0;
        const color = fullnessColor(f);
        L.circle(at(s), { radius: 150 + 650 * Math.sqrt(s.occupancy / maxOcc), color, weight: 2, fillColor: color, fillOpacity: 0.35, interactive: false })
          .addTo(layers.count);
        const text = f >= 0.5 && f <= 0.85 ? "#000" : "#fff";
        badge(at(s), `<span style="background:${color};color:${text}">${s.occupancy}/${s.effectiveCapacity}</span>`, "count-label")
          .bindPopup(`<strong>${esc(s.name)}</strong><br>${s.occupancy} of ${s.effectiveCapacity} planned places used (${Math.round(f * 100)}%)`)
          .addTo(layers.count);
      }
    }

    if (vis("L-ems")) {
      for (const n of emsNodes) {
        const color = n.emsVehicles === 0 ? "#c62828" : "#0a5eb0";
        badge(at(n), `<span style="background:${color}">${n.emsVehicles}</span>`, "ems-badge")
          .bindPopup(`<strong>${esc(n.name)}</strong><br>${n.emsVehicles} EMS vehicle(s) stationed here`)
          .addTo(layers.ems);
      }
    }

    if (vis("L-rescue")) {
      for (const p of rescue) {
        dot(at(p), "#d81b60", 8)
          .bindPopup(`<strong>${p.people} people still awaiting evacuation</strong><br>Near ${esc(p.name)}`)
          .addTo(layers.rescue);
      }
    }

    layers.heat.setPoints(vis("L-heat") ? people : []);

    if (!state.fitted) {
      const all = nodes.filter(located).map(at);
      if (all.length) state.map.fitBounds(all, { padding: [30, 30] });
      state.fitted = true;
    }
  }

  // ---------- Side panel: plan summary and live incidents ----------
  function renderPanel() {
    const d = state.data;
    const stranded = d.stranded.reduce((sum, s) => sum + s.people, 0);
    const emsWaiting = d.emsLeft.reduce((sum, s) => sum + s.people, 0);
    const people = d.nodes.reduce((sum, n) => sum + n.population, 0)
      + d.incidents.filter((i) => i.kind === "people").reduce((sum, i) => sum + Number(i.value), 0);
    const rows = [
      ["People to move", people.toLocaleString()],
      ["Everyone safe by", d.completionMin >= 0 ? `minute ${d.completionMin}` : "not reached", d.completionMin < 0],
      ["Last car arrives", `minute ${d.carCompletionMin}`],
      ["Last EMS drop-off", `minute ${d.emsCompletionMin}`],
      ["Car convoys", d.convoys.length],
      ["EMS runs", d.emsTrips.length],
      ["Not yet assigned", (stranded + emsWaiting).toLocaleString(), stranded + emsWaiting > 0],
    ];
    if (d.shortfall) rows.push(["Shelter shortfall", `${d.shortfall.demand} people, ${d.shortfall.beds} beds`, true]);
    $("summary").innerHTML = rows.map(([k, v, bad]) => `<dt>${esc(k)}</dt><dd${bad ? ' class="bad"' : ""}>${esc(v)}</dd>`).join("");

    $("incidents").innerHTML = d.incidents.map((inc, i) => `<li><span><strong>Minute ${inc.minute}</strong> · ${esc(describe(inc))}${replanText(inc)}</span><button type="button" data-remove="${i}">Remove</button></li>`).join("");
    $("btn-clear").hidden = d.incidents.length === 0;
    fillTargets();
  }

  const describe = (inc) => inc.kind === "road" ? `Road ${inc.target}: ${inc.value}`
    : inc.kind === "shelter" ? `Shelter ${inc.target} closed`
    : `${inc.value} more people at ${inc.target}`;

  // The planner's own event line says how many trips it re-planned
  function replanText(inc) {
    const ev = state.data.events.find((e) => e.time === inc.minute && e.text.includes(inc.target));
    if (!ev) return "";
    if (ev.vehiclesReplanned + ev.emsTripsReplanned === 0) return '<br><span class="hint">Known before those trips were planned; routed around it</span>';
    return `<br><span class="hint">Re-planned ${ev.vehiclesReplanned} cars and ${ev.emsTripsReplanned} EMS runs</span>`;
  }

  function fillTargets() {
    const kind = $("inc-kind").value, d = state.data;
    if (fillTargets.kind === kind && fillTargets.data === d) return;
    fillTargets.kind = kind; fillTargets.data = d;
    const previous = $("inc-target").value;
    const options = kind === "road" ? d.roads.map((r) => r.id)
      : kind === "shelter" ? d.nodes.filter((n) => n.shelter).map((n) => n.name)
      : d.nodes.map((n) => n.name);
    $("inc-target").innerHTML = options.map((o) => `<option>${esc(o)}</option>`).join("");
    if (options.includes(previous)) $("inc-target").value = previous;
    $("inc-target-label").textContent = kind === "road" ? "Road" : kind === "shelter" ? "Shelter" : "Town";
    $("inc-condition-group").hidden = kind !== "road";
    $("inc-people-group").hidden = kind !== "people";
  }

  async function changePlan(work, message) {
    $("btn-incident").disabled = true;
    setIncStatus("Re-planning…");
    try {
      state.data = await work();
      render();
      setIncStatus(message(state.data));
      $("updated").textContent = `Planner: ${state.data.scenario} · re-planned ${new Date().toLocaleTimeString()}`;
    } catch (e) {
      setIncStatus(e.message, true);
    } finally {
      $("btn-incident").disabled = false;
    }
  }
  function setIncStatus(msg, err) { $("inc-status").textContent = msg; $("inc-status").classList.toggle("error", !!err); }

  $("inc-kind").addEventListener("change", fillTargets);
  $("incident-form").addEventListener("submit", (e) => {
    e.preventDefault();
    const kind = $("inc-kind").value;
    const incident = {
      minute: $("inc-minute").valueAsNumber,
      kind,
      target: $("inc-target").value,
      value: kind === "road" ? $("inc-condition").value : kind === "people" ? String($("inc-people").valueAsNumber) : "closed",
    };
    if (!Number.isInteger(incident.minute) || incident.minute < 0) return $("inc-minute").reportValidity();
    changePlan(() => sendJson("POST", "/incidents", incident), (d) => `Re-planned: everyone safe by minute ${d.completionMin}.`);
  });
  $("incidents").addEventListener("click", (e) => {
    const i = e.target.dataset.remove;
    if (i !== undefined) changePlan(() => sendJson("DELETE", `/incidents/${i}`), () => "Incident removed.");
  });
  $("btn-clear").onclick = () => changePlan(() => sendJson("DELETE", "/incidents"), () => "All incidents cleared; back to the base plan.");

  const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

  // ---------- Refresh loop ----------
  async function refresh() {
    try {
      state.data = await fetchAll();
      render();
      const t = new Date().toLocaleTimeString();
      $("updated").textContent = `${state.data.scenario} planner data · ${t}`;
      $("status").textContent = "";
      $("status").classList.remove("error");
    } catch (e) {
      $("status").textContent = `Could not refresh data: ${e.message}`;
      $("status").classList.add("error");
    }
  }

  // ---------- Map (Leaflet + OpenStreetMap tiles; no API key needed) ----------
  function initMap() {
    if (typeof L === "undefined") {
      $("map").innerHTML = '<p class="map-fallback">The map library could not be loaded (offline?). The plan and incidents still work.</p>';
      return;
    }
    $("map").innerHTML = "";
    state.map = L.map("map").setView([state.data.mapCenter.lat, state.data.mapCenter.lng], 11);
    L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
      maxZoom: 19,
      attribution: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a> contributors',
    }).addTo(state.map);
    // Drawing order: roads and routes under everything, markers on top
    const group = () => L.layerGroup().addTo(state.map);
    state.layers = { roads: group(), routes: group(), incidents: group(), count: group(), shelters: group(), ems: group(), rescue: group() };
    state.layers.heat = new HeatLayer().addTo(state.map);
    ["L-shelters", "L-heat", "L-ems", "L-count", "L-rescue", "L-routes"].forEach((id) => $(id).addEventListener("change", () => state.data && render()));
  }

  (async () => {
    try {
      state.data = await fetchAll();
    } catch (error) {
      $("status").textContent = `Could not load data: ${error.message}`;
      $("status").classList.add("error");
      return;
    }
    initMap();
    render();
    $("updated").textContent = `Planner: ${state.data.scenario} · ${state.data.convoys.length} planned convoys`;
    $("btn-refresh").onclick = refresh;
    state.timer = setInterval(refresh, cfg.REFRESH_MS);
  })();
})();
