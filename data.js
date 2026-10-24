const { execFileSync } = require("child_process");
const fs = require("fs");
const os = require("os");
const path = require("path");

const ROOT = __dirname;
const SOURCE = path.join(ROOT, "input.txt");
const CPP_SOURCES = [
  "advisor.cpp",
  "main.cpp",
  "maxflow.cpp",
  "parser.cpp",
  "planner.cpp",
  "report.cpp",
  "risk.cpp",
  "simulate.cpp",
].map((file) => path.join(ROOT, "src", file));
// Live incidents shared by both servers: the EMS dashboard writes them, every
// request re-plans when the file changes. One line per incident in the
// planner's --events format, e.g. "30 | road | A-B | Closed".
const EVENTS_FILE = path.resolve(process.env.LIVE_EVENTS || path.join(ROOT, "live", "events.txt"));

// Newest modification time of the planner's C++ sources, to spot a stale build.
function newestSourceTime() {
  const dir = path.join(ROOT, "src");
  return Math.max(...fs.readdirSync(dir).map((file) => fs.statSync(path.join(dir, file)).mtimeMs));
}

let cachedBinary = null;
function plannerBinary() {
  if (cachedBinary) return cachedBinary;
  cachedBinary = findOrBuildBinary();
  return cachedBinary;
}

function findOrBuildBinary() {
  if (process.env.EVAC_BINARY) {
    const configured = path.resolve(process.env.EVAC_BINARY);
    if (!fs.existsSync(configured)) throw new Error(`EVAC_BINARY does not exist: ${configured}`);
    return configured;
  }

  const candidates = [
    path.join(ROOT, "build", "evac"),
    path.join(ROOT, "build", "evac.exe"),
    path.join(ROOT, "evac.exe"),
  ];
  // A build older than the sources would miss newer planner features (e.g. --events)
  const sourceTime = newestSourceTime();
  const existing = candidates.find((candidate) => fs.existsSync(candidate) && fs.statSync(candidate).mtimeMs >= sourceTime);
  if (existing) return existing;
  const stale = candidates.find((candidate) => fs.existsSync(candidate));
  if (stale) console.log(`${path.relative(ROOT, stale)} is older than src/; compiling a fresh planner with g++`);

  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "dec2026-planner-"));
  const binary = path.join(directory, process.platform === "win32" ? "evac.exe" : "evac");
  try {
    const flags = ["-std=c++17", "-O2", ...(process.platform === "win32" ? ["-static"] : [])];
    execFileSync("g++", [...flags, "-o", binary, ...CPP_SOURCES], {
      cwd: ROOT,
      stdio: "pipe",
    });
  } catch (error) {
    fs.rmSync(directory, { recursive: true, force: true });
    const details = error.stderr?.toString().trim() || error.message;
    throw new Error(`Could not build the evacuation planner with g++: ${details}`);
  }
  process.once("exit", () => fs.rmSync(directory, { recursive: true, force: true }));
  return binary;
}

// Runs the planner on input.txt plus the given incident lines and returns its JSON plan.
function loadData(incidents = readIncidents()) {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "dec2026-plan-"));
  const planPath = path.join(directory, "plan.json");
  const reportPath = path.join(directory, "report.txt");
  const eventsPath = path.join(directory, "events.txt");
  try {
    const args = [SOURCE, "-o", reportPath, "--json", planPath];
    if (incidents.length) {
      fs.writeFileSync(eventsPath, incidents.map(incidentLine).join("\n") + "\n");
      args.push("--events", eventsPath);
    }
    execFileSync(plannerBinary(), args, {
      cwd: ROOT,
      stdio: ["ignore", "ignore", "pipe"],
    });
    const plan = JSON.parse(fs.readFileSync(planPath, "utf8"));
    plan.report = fs.readFileSync(reportPath, "utf8");
    plan.incidents = incidents;
    const locatedNodes = plan.nodes.filter((node) => Number.isFinite(node.lat) && Number.isFinite(node.lon));
    if (locatedNodes.length === 0) throw new Error("Planner output contains no nodes with map coordinates");
    plan.mapCenter = {
      lat: locatedNodes.reduce((sum, node) => sum + node.lat, 0) / locatedNodes.length,
      lng: locatedNodes.reduce((sum, node) => sum + node.lon, 0) / locatedNodes.length,
    };
    return plan;
  } catch (error) {
    const details = error.stderr?.toString().trim().replace(/^Error: /, "");
    throw new Error(details ? `Planner: ${details}` : `Could not load the evacuation planner data: ${error.message}`);
  } finally {
    fs.rmSync(directory, { recursive: true, force: true });
  }
}

// ---------- Live incidents ----------
// An incident is { minute, kind: "road" | "shelter" | "people", target, value }.
const INCIDENT_KINDS = new Set(["road", "shelter", "people"]);

function incidentLine(incident) {
  return [incident.minute, incident.kind, incident.target, incident.value].join(" | ");
}

function readIncidents() {
  let text;
  try {
    text = fs.readFileSync(EVENTS_FILE, "utf8");
  } catch {
    return [];
  }
  return text.split(/\r?\n/).filter((line) => line.trim() && !line.trim().startsWith("#")).map((line) => {
    const [minute, kind, target, value] = line.split("|").map((field) => field.trim());
    return { minute: Number(minute), kind, target, value };
  });
}

function writeIncidents(incidents) {
  fs.mkdirSync(path.dirname(EVENTS_FILE), { recursive: true });
  // Write then rename, so the other server never reads a half-written file
  const temp = `${EVENTS_FILE}.${process.pid}.tmp`;
  fs.writeFileSync(temp, incidents.map(incidentLine).join("\n") + (incidents.length ? "\n" : ""));
  fs.renameSync(temp, EVENTS_FILE);
}

function parseIncident(input) {
  const minute = input?.minute;
  if (!Number.isInteger(minute) || minute < 0 || minute > 10000) throw new Error("minute must be a whole number from 0 to 10000");
  const kind = input?.kind;
  if (!INCIDENT_KINDS.has(kind)) throw new Error("kind must be road, shelter or people");
  const target = String(input?.target ?? "").trim();
  if (!target || target.includes("|") || target.length > 200) throw new Error("A road, shelter or town is required");
  let value = String(input?.value ?? (kind === "shelter" ? "closed" : "")).trim();
  if (!value || value.includes("|") || value.length > 40) throw new Error("A condition or number of people is required");
  if (kind === "people" && !/^\d+$/.test(value)) throw new Error("People must be a whole number");
  return { minute, kind, target, value };
}

// The current plan, re-run whenever input.txt or the incidents file changes
// (including changes made by the other server).
function createLivePlan() {
  let cache = null;
  const stamp = () => {
    const mtime = (file) => { try { return fs.statSync(file).mtimeMs; } catch { return 0; } };
    return `${mtime(SOURCE)}:${mtime(EVENTS_FILE)}`;
  };
  const current = () => {
    const key = stamp();
    if (!cache || cache.key !== key) cache = { key, plan: loadData() };
    return cache.plan;
  };
  return {
    current,
    // Plans with the new incident first, so a rejected one never reaches the shared file
    add(input) {
      const incident = parseIncident(input);
      const incidents = [...readIncidents(), incident].sort((a, b) => a.minute - b.minute);
      const plan = loadData(incidents);
      writeIncidents(incidents);
      cache = { key: stamp(), plan };
      return plan;
    },
    remove(index) {
      const incidents = readIncidents();
      if (!Number.isInteger(index) || index < 0 || index >= incidents.length) throw new Error("Unknown incident");
      incidents.splice(index, 1);
      writeIncidents(incidents);
      return current();
    },
    clear() {
      writeIncidents([]);
      return current();
    },
  };
}

const CAR_TYPES = new Set(["car", "suv", "van", "motorcycle", "none"]);

function parsePreferences(input) {
  const carType = input?.carType ?? "car";
  if (!CAR_TYPES.has(carType)) throw new Error("Unknown vehicle type");
  const flag = (name) => {
    const value = input?.[name] ?? false;
    if (typeof value !== "boolean") throw new Error(`${name} must be true or false`);
    return value;
  };
  const needsShelter = flag("needsShelter");
  const hasTent = flag("hasTent");
  const openSeats = input?.openSeats ?? 0;
  if (!Number.isInteger(openSeats) || openSeats < 0 || openSeats > 100) {
    throw new Error("openSeats must be a whole number from 0 to 100");
  }
  let tentPersonCount = null;
  if (hasTent) {
    tentPersonCount = input?.tentPersonCount;
    if (!Number.isInteger(tentPersonCount) || tentPersonCount < 1 || tentPersonCount > 100) {
      throw new Error("tentPersonCount must be a whole number from 1 to 100 when hasTent is true");
    }
  }
  return { carType, needsShelter, hasTent, tentPersonCount, openSeats };
}

function routeFor(plan, location) {
  const preferences = parsePreferences(location);
  const lat = Number(location?.lat);
  const lng = Number(location?.lng);
  if (!Number.isFinite(lat) || !Number.isFinite(lng) || lat < -90 || lat > 90 || lng < -180 || lng > 180) {
    throw new Error("A valid latitude and longitude are required");
  }

  const located = plan.nodes
    .map((node, id) => ({ ...node, id }))
    .filter((node) => Number.isFinite(node.lat) && Number.isFinite(node.lon));
  if (located.length === 0) throw new Error("The planner has no geolocated nodes");

  const distanceTo = (node) => {
    const radians = Math.PI / 180;
    const dLat = (node.lat - lat) * radians;
    const dLng = (node.lon - lng) * radians;
    const h = Math.sin(dLat / 2) ** 2
      + Math.cos(lat * radians) * Math.cos(node.lat * radians) * Math.sin(dLng / 2) ** 2;
    return 6371000 * 2 * Math.asin(Math.sqrt(h));
  };
  const nodeValue = (id) => {
    const node = plan.nodes[id];
    if (!node || !Number.isFinite(node.lat) || !Number.isFinite(node.lon)) {
      throw new Error("The planner route references a node without map coordinates");
    }
    return { id, name: node.name, lat: node.lat, lng: node.lon };
  };

  // Link the requester to the closest community that already has a planned escape
  // (a convoy, or an EMS pickup without a vehicle), or to an open shelter if that is closer.
  const ems = preferences.carType === "none";
  const hasRoute = (node) => ems
    ? plan.emsTrips.some((t) => t.zone === node.id && t.shelter >= 0) || plan.emsLeft.some((l) => l.node === node.id)
    : plan.convoys.some((c) => c.origin === node.id && c.legs.length > 0);
  const choices = located.filter((node) => (node.shelter && node.closedFrom < 0) || (!node.shelter && hasRoute(node)));
  if (choices.length === 0) throw new Error("The planner has no communities with an assigned route");
  const origin = choices.reduce((best, node) => distanceTo(node) < distanceTo(best) ? node : best);
  const start = { startCommunity: origin.name, startDistanceKm: Math.round(distanceTo(origin) / 100) / 10 };

  if (origin.shelter) {
    return withPreferences({
      nodes: [nodeValue(origin.id)],
      origin: origin.name,
      shelter: origin.name,
      plannedArrivalMin: 0,
      scenario: plan.scenario,
      ...start,
    }, preferences, lat, lng);
  }

  // No vehicle: the planner's EMS vans collect people without a ride
  if (ems) {
    const trip = plan.emsTrips
      .filter((t) => t.zone === origin.id && t.shelter >= 0)
      .sort((a, b) => a.pickupStart - b.pickupStart)[0];
    if (!trip) {
      const waiting = plan.emsLeft.some((left) => left.node === origin.id);
      throw new Error(waiting
        ? `EMS pickups from ${origin.name} are not scheduled yet (no van or shelter place is free). Call 911 if you are in danger.`
        : `The planner has no EMS pickup from ${origin.name}`);
    }
    return withPreferences({
      nodes: [origin.id, ...trip.outbound.map((leg) => leg[2])].map(nodeValue),
      origin: origin.name,
      shelter: plan.nodes[trip.shelter].name,
      plannedArrivalMin: trip.arrival,
      ems: { pickupMin: trip.pickupStart, vehicle: trip.vehicle },
      scenario: plan.scenario,
      ...start,
    }, preferences, lat, lng);
  }

  const candidates = plan.convoys
    .filter((convoy) => convoy.origin === origin.id && convoy.legs.length > 0)
    .sort((a, b) => a.arrival - b.arrival || b.people - a.people);
  const convoy = candidates[0];
  if (!convoy) throw new Error(`The planner has no assigned route from ${origin.name}`);

  const nodeIds = [origin.id, ...convoy.legs.map((leg) => leg[2])];
  return withPreferences({
    nodes: nodeIds.map(nodeValue),
    origin: origin.name,
    shelter: plan.nodes[convoy.shelter].name,
    plannedArrivalMin: convoy.arrival,
    scenario: plan.scenario,
    ...start,
  }, preferences, lat, lng);
}

// The requester's own location is always the first stop, so the route starts where they are.
// A positive open-seat count makes it the muster point where riders join.
function withPreferences(route, preferences, lat, lng) {
  const musterPoint = preferences.openSeats > 0 ? { id: "muster-point", name: "Your muster point", lat, lng } : null;
  const start = musterPoint || { id: "start", name: route.ems ? "Your location (wait here for EMS)" : "Your location", lat, lng };
  return { ...route, nodes: [start, ...route.nodes], preferences, musterPoint };
}

function sendJson(res, status, value) {
  res.writeHead(status, { "Content-Type": "application/json; charset=utf-8" });
  res.end(JSON.stringify(value));
}

async function readJsonBody(req) {
  // A JSON content type also keeps other sites from posting with the session cookie
  if (!/^application\/json\b/i.test(req.headers["content-type"] || "")) throw new Error("Send the request as application/json");
  let body = "";
  for await (const chunk of req) {
    body += chunk;
    if (body.length > 16_384) throw new Error("Request body is too large");
  }
  return JSON.parse(body);
}

// `live` comes from createLivePlan(). Only the authenticated EMS server passes
// { operator: true }, which enables the incident endpoints.
async function handleApiRequest(req, res, live, { operator = false } = {}) {
  const pathname = new URL(req.url, "http://localhost").pathname;
  const respond = async (work) => {
    try {
      sendJson(res, 200, await work());
    } catch (error) {
      sendJson(res, 400, { error: error.message });
    }
    return true;
  };
  if (pathname === "/api/data" && req.method === "GET") {
    try {
      sendJson(res, 200, live.current());
    } catch (error) {
      sendJson(res, 500, { error: error.message });
    }
    return true;
  }
  // The scenario file and live incidents, so the playground can re-run the plan step by step
  if (pathname === "/api/scenario" && req.method === "GET") {
    try {
      sendJson(res, 200, { name: path.basename(SOURCE), text: fs.readFileSync(SOURCE, "utf8"), incidents: readIncidents() });
    } catch (error) {
      sendJson(res, 500, { error: error.message });
    }
    return true;
  }
  if (pathname === "/api/route" && req.method === "POST") {
    return respond(async () => routeFor(live.current(), await readJsonBody(req)));
  }
  if (operator && pathname === "/api/incidents") {
    if (req.method === "POST") return respond(async () => live.add(await readJsonBody(req)));
    if (req.method === "DELETE") return respond(async () => live.clear());
  }
  const one = operator && pathname.match(/^\/api\/incidents\/(\d+)$/);
  if (one && req.method === "DELETE") return respond(async () => live.remove(Number(one[1])));
  if (pathname.startsWith("/api/")) {
    sendJson(res, 404, { error: "API endpoint not found" });
    return true;
  }
  return false;
}

module.exports = { createLivePlan, handleApiRequest, loadData, routeFor };
