const fs = require("fs");
const path = require("path");

const ROOT = __dirname;

function loadData() {
  const source = fs.readFileSync(path.join(ROOT, "input.txt"), "utf8");
  const supplemental = JSON.parse(fs.readFileSync(path.join(ROOT, "missinginput.txt"), "utf8"));
  const towns = [];
  const townByName = new Map();
  const townPattern = /^\s*\d+\.\s+(.+?)\s+\(([^)]+)\)\s*$/gm;
  let match;

  while ((match = townPattern.exec(source))) {
    const remainder = source.slice(townPattern.lastIndex, source.indexOf("\n\n", townPattern.lastIndex) < 0
      ? source.length
      : source.indexOf("\n\n", townPattern.lastIndex));
    const longitude = remainder.match(/Longitude:\s*(-?\d+(?:\.\d+)?)/);
    const latitude = remainder.match(/Latitude:\s*(-?\d+(?:\.\d+)?)/);
    const capacity = remainder.match(/Shelter capacity:\s*(\d+)/);
    const status = remainder.match(/Status:\s*(Safe|Unsafe|Evacuation)/i);
    if (!longitude || !latitude || !capacity || !status) {
      throw new Error(`Missing location, capacity, or status for ${match[1]} in input.txt`);
    }

    const town = {
      id: `N${towns.length + 1}`,
      name: match[1],
      type: match[2],
      lng: Number(longitude[1]),
      lat: Number(latitude[1]),
      capacity: Number(capacity[1]),
      status: status[1],
    };
    towns.push(town);
    townByName.set(town.name, town);
  }
  if (towns.length === 0) throw new Error("No town data found in input.txt");

  const supplementalByName = (key) => {
    const map = new Map(supplemental[key].map((record) => [record.name, record]));
    for (const town of towns) {
      if (!map.has(town.name)) throw new Error(`Missing ${key} data for ${town.name} in missinginput.txt`);
    }
    return map;
  };
  const shelterData = supplementalByName("shelters");
  const nodeData = supplementalByName("nodes");
  const shelters = towns.map((town) => ({
    id: town.id,
    name: town.name,
    lat: town.lat,
    lng: town.lng,
    capacity: town.capacity,
    occupancy: Number(shelterData.get(town.name).occupancy),
    status: town.status,
  }));
  const nodes = towns.map((town) => ({
    id: town.id,
    name: town.name,
    lat: town.lat,
    lng: town.lng,
    radiusM: Number(nodeData.get(town.name).radiusM),
    emsVehicles: Number(nodeData.get(town.name).emsVehicles),
  }));

  const routes = [];
  const routePattern = /^Start node:\s*(.+?)\s*\r?\nEnd node:\s*(.+?)\s*$/gm;
  while ((match = routePattern.exec(source))) {
    const end = source.indexOf("\n\n", routePattern.lastIndex);
    const section = source.slice(routePattern.lastIndex, end < 0 ? source.length : end);
    const distance = section.match(/Driving distance:\s*(\d+(?:\.\d+)?)\s*km/);
    const duration = section.match(/Driving time:\s*(\d+(?:\.\d+)?)\s*hours/);
    const capacity = section.match(/Road capacity:\s*(\d+)\s*cars per hour/);
    const bidirectional = section.match(/Bidirectional:\s*(true|false)/i);
    if (!distance || !duration) continue;
    if (!townByName.has(match[1]) || !townByName.has(match[2])) continue;
    routes.push({
      from: match[1],
      to: match[2],
      distanceM: Math.round(Number(distance[1]) * 1000),
      durationMin: Math.round(Number(duration[1]) * 60),
      capacity: capacity ? Number(capacity[1]) : null,
      bidirectional: bidirectional ? bidirectional[1].toLowerCase() === "true" : true,
    });
  }
  if (routes.length === 0) throw new Error("No pairwise driving distances found in input.txt");

  const spreadPeople = (key, extra = () => ({})) => {
    const result = [];
    (supplemental[key] || []).forEach((group, groupIndex) => {
      const town = townByName.get(group.name);
      if (!town) throw new Error(`Unknown town "${group.name}" in missinginput.txt ${key}`);
      const count = Number(group.count);
      const spread = Number(group.spreadKm);
      if (!Number.isInteger(count) || count < 0 || !Number.isFinite(spread) || spread < 0) {
        throw new Error(`Invalid ${key} data for ${group.name} in missinginput.txt`);
      }
      for (let i = 0; i < count; i++) {
        const angle = (i + groupIndex * 0.37) * 2.399963229728653;
        const radiusKm = spread * Math.sqrt((i + 0.5) / Math.max(1, count));
        result.push({
          lat: town.lat + (radiusKm * Math.cos(angle)) / 111.32,
          lng: town.lng + (radiusKm * Math.sin(angle)) / (111.32 * Math.cos((town.lat * Math.PI) / 180)),
          ...extra(town, i),
        });
      }
    });
    return result;
  };
  if (!Array.isArray(supplemental.peopleByTown)) throw new Error("Missing peopleByTown data in missinginput.txt");
  const people = spreadPeople("peopleByTown");
  const rescue = spreadPeople("rescueByTown", (town, i) => ({ id: `R-${town.id}-${i + 1}`, town: town.name }));

  const center = {
    lat: Number(source.match(/input longitude\s+-?\d+(?:\.\d+)?,\s*latitude\s+(-?\d+(?:\.\d+)?)/i)?.[1]),
    lng: Number(source.match(/input longitude\s+(-?\d+(?:\.\d+)?)/i)?.[1]),
  };
  if (!Number.isFinite(center.lat) || !Number.isFinite(center.lng)) {
    throw new Error("Map center coordinates not found in input.txt");
  }

  return { center, towns, shelters, people, rescue, nodes, routes };
}

function routeFor(data, location) {
  const lat = Number(location?.lat);
  const lng = Number(location?.lng);
  if (!Number.isFinite(lat) || !Number.isFinite(lng) || lat < -90 || lat > 90 || lng < -180 || lng > 180) {
    throw new Error("A valid latitude and longitude are required");
  }

  const distanceTo = (a, b) => {
    const radians = Math.PI / 180;
    const dLat = (b.lat - a.lat) * radians;
    const dLng = (b.lng - a.lng) * radians;
    const h = Math.sin(dLat / 2) ** 2 + Math.cos(a.lat * radians) * Math.cos(b.lat * radians) * Math.sin(dLng / 2) ** 2;
    return 6371000 * 2 * Math.asin(Math.sqrt(h));
  };
  const start = data.towns.reduce((closest, town) =>
    distanceTo({ lat, lng }, town) < distanceTo({ lat, lng }, closest) ? town : closest
  );
  const graph = new Map(data.towns.map((town) => [town.name, []]));
  for (const route of data.routes) {
    graph.get(route.from).push({ name: route.to, distanceM: route.distanceM });
    if (route.bidirectional) graph.get(route.to).push({ name: route.from, distanceM: route.distanceM });
  }

  const distances = new Map(data.towns.map((town) => [town.name, Infinity]));
  const previous = new Map();
  const remaining = new Set(data.towns.map((town) => town.name));
  distances.set(start.name, 0);
  while (remaining.size) {
    let current = null;
    for (const name of remaining) {
      if (current === null || distances.get(name) < distances.get(current)) current = name;
    }
    if (current === null || distances.get(current) === Infinity) break;
    remaining.delete(current);
    for (const edge of graph.get(current)) {
      const candidate = distances.get(current) + edge.distanceM;
      if (candidate < distances.get(edge.name)) {
        distances.set(edge.name, candidate);
        previous.set(edge.name, current);
      }
    }
  }

  const destinations = data.towns.filter((town) => town.status.toLowerCase() === "safe");
  if (destinations.length === 0) throw new Error("No safe destinations are listed in input.txt");
  const destination = destinations.reduce((best, town) =>
    distances.get(town.name) < distances.get(best.name) ? town : best
  );
  const pathNames = [];
  for (let name = destination.name; name !== start.name; name = previous.get(name)) {
    if (!name) throw new Error(`No road route from ${start.name} to ${destination.name}`);
    pathNames.unshift(name);
  }
  if (pathNames.length === 0) pathNames.push(destination.name);
  return {
    nodes: pathNames.map((name) => {
      const town = data.towns.find((item) => item.name === name);
      return { id: town.id, name: `${town.name}${town.status.toLowerCase() === "safe" ? " (safe zone)" : ""}`, lat: town.lat, lng: town.lng };
    }),
  };
}

function sendJson(res, status, value) {
  res.writeHead(status, { "Content-Type": "application/json; charset=utf-8" });
  res.end(JSON.stringify(value));
}

async function handleApiRequest(req, res, data) {
  const pathname = new URL(req.url, "http://localhost").pathname;
  if (pathname === "/api/data" && req.method === "GET") {
    sendJson(res, 200, { ...data, mapCenter: data.center });
    return true;
  }
  if (pathname === "/api/route" && req.method === "POST") {
    try {
      let body = "";
      for await (const chunk of req) {
        body += chunk;
        if (body.length > 16_384) throw new Error("Request body is too large");
      }
      const result = routeFor(data, JSON.parse(body));
      sendJson(res, 200, result);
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

module.exports = { handleApiRequest, loadData };
