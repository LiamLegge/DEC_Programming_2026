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

function plannerBinary() {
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
  const existing = candidates.find((candidate) => fs.existsSync(candidate));
  if (existing) return existing;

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

function loadData() {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "dec2026-plan-"));
  const planPath = path.join(directory, "plan.json");
  const reportPath = path.join(directory, "report.txt");
  try {
    execFileSync(plannerBinary(), [SOURCE, "-o", reportPath, "--json", planPath], {
      cwd: ROOT,
      stdio: ["ignore", "ignore", "pipe"],
    });
    const plan = JSON.parse(fs.readFileSync(planPath, "utf8"));
    const locatedNodes = plan.nodes.filter((node) => Number.isFinite(node.lat) && Number.isFinite(node.lon));
    if (locatedNodes.length === 0) throw new Error("Planner output contains no nodes with map coordinates");
    plan.mapCenter = {
      lat: locatedNodes.reduce((sum, node) => sum + node.lat, 0) / locatedNodes.length,
      lng: locatedNodes.reduce((sum, node) => sum + node.lon, 0) / locatedNodes.length,
    };
    return plan;
  } catch (error) {
    const details = error.stderr?.toString().trim();
    throw new Error(`Could not load the evacuation planner data: ${details || error.message}`);
  } finally {
    fs.rmSync(directory, { recursive: true, force: true });
  }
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
  const nearest = located.reduce((best, node) => distanceTo(node) < distanceTo(best) ? node : best);
  const nodeValue = (id) => {
    const node = plan.nodes[id];
    if (!node || !Number.isFinite(node.lat) || !Number.isFinite(node.lon)) {
      throw new Error("The planner route references a node without map coordinates");
    }
    return { id, name: node.name, lat: node.lat, lng: node.lon };
  };

  if (nearest.shelter && nearest.closedFrom < 0) {
    return withPreferences({
      nodes: [nodeValue(nearest.id)],
      origin: nearest.name,
      shelter: nearest.name,
      plannedArrivalMin: 0,
      scenario: plan.scenario,
    }, preferences, lat, lng);
  }

  const origins = located.filter((node) => !node.shelter && node.population > 0);
  const origin = origins.reduce((best, node) => distanceTo(node) < distanceTo(best) ? node : best, origins[0]);
  if (!origin) throw new Error("The planner has no evacuation zones with map coordinates");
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
  }, preferences, lat, lng);
}

// A positive open-seat count makes the requester's location the first stop (muster point).
function withPreferences(route, preferences, lat, lng) {
  const musterPoint = preferences.openSeats > 0 ? { id: "muster-point", name: "Your muster point", lat, lng } : null;
  return { ...route, nodes: musterPoint ? [musterPoint, ...route.nodes] : route.nodes, preferences, musterPoint };
}

function sendJson(res, status, value) {
  res.writeHead(status, { "Content-Type": "application/json; charset=utf-8" });
  res.end(JSON.stringify(value));
}

async function handleApiRequest(req, res, plan) {
  const pathname = new URL(req.url, "http://localhost").pathname;
  if (pathname === "/api/data" && req.method === "GET") {
    sendJson(res, 200, plan);
    return true;
  }
  if (pathname === "/api/route" && req.method === "POST") {
    try {
      let body = "";
      for await (const chunk of req) {
        body += chunk;
        if (body.length > 16_384) throw new Error("Request body is too large");
      }
      const route = routeFor(plan, JSON.parse(body));
      sendJson(res, 200, route);
    } catch (error) {
      sendJson(res, 400, { error: error.message });
    }
    return true;
  }
  if (pathname.startsWith("/api/")) {
    sendJson(res, 404, { error: "API endpoint not found" });
    return true;
  }
  return false;
}

module.exports = { handleApiRequest, loadData, routeFor };
