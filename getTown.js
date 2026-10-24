const fs = require("node:fs");
const { randomInt } = require("node:crypto");
const readline = require("node:readline/promises");
const { stdin, stdout } = require("node:process");

const OUTPUT_FILE = "nearby_towns.txt";
const TOWN_LIMIT = 10;
const MAX_SHELTER_CAPACITY = 2000;
const SEARCH_RADII_KM = [25, 50, 75, 100, 150];
const OVERPASS_ENDPOINTS = [
    "https://overpass-api.de/api/interpreter",
    "https://overpass.kumi.systems/api/interpreter"
];

function parseCoordinate(value, label, min, max) {
    const coordinate = Number(value);
    if (!Number.isFinite(coordinate) || coordinate < min || coordinate > max) {
        throw new Error(`${label} must be a number between ${min} and ${max}.`);
    }
    return coordinate;
}

function distanceKm(lat1, lon1, lat2, lon2) {
    const radians = degrees => degrees * Math.PI / 180;
    const deltaLat = radians(lat2 - lat1);
    const deltaLon = radians(lon2 - lon1);
    const value =
        Math.sin(deltaLat / 2) ** 2 +
        Math.cos(radians(lat1)) * Math.cos(radians(lat2)) *
        Math.sin(deltaLon / 2) ** 2;

    return 6371 * 2 * Math.atan2(Math.sqrt(value), Math.sqrt(1 - value));
}

async function getCoordinates() {
    if (process.argv.length >= 4) {
        return {
            longitude: parseCoordinate(process.argv[2], "Longitude", -180, 180),
            latitude: parseCoordinate(process.argv[3], "Latitude", -90, 90)
        };
    }

    const prompt = readline.createInterface({ input: stdin, output: stdout });
    try {
        const longitude = parseCoordinate(
            await prompt.question("Enter longitude: "),
            "Longitude",
            -180,
            180
        );
        const latitude = parseCoordinate(
            await prompt.question("Enter latitude: "),
            "Latitude",
            -90,
            90
        );
        return { longitude, latitude };
    } finally {
        prompt.close();
    }
}

function buildQuery(latitude, longitude, radiusKm) {
    const radiusMeters = radiusKm * 1000;
    return `
        [out:json][timeout:30];
        (
          node["place"~"^(town|village|hamlet|locality)$"](around:${radiusMeters},${latitude},${longitude});
          way["place"~"^(town|village|hamlet|locality)$"](around:${radiusMeters},${latitude},${longitude});
          relation["place"~"^(town|village|hamlet|locality)$"](around:${radiusMeters},${latitude},${longitude});
        );
        out center tags;
    `;
}

async function queryOverpass(query) {
    const errors = [];

    for (const endpoint of OVERPASS_ENDPOINTS) {
        try {
            const response = await fetch(endpoint, {
                method: "POST",
                headers: {
                    "Accept": "application/json",
                    "Content-Type": "application/x-www-form-urlencoded; charset=UTF-8",
                    "User-Agent": "NearbyTownsScript/1.0"
                },
                body: new URLSearchParams({ data: query })
            });

            if (!response.ok) {
                errors.push(`${endpoint}: HTTP ${response.status}`);
                continue;
            }

            const data = await response.json();
            if (!Array.isArray(data.elements)) {
                errors.push(`${endpoint}: unexpected response format`);
                continue;
            }
            return data.elements;
        } catch (error) {
            errors.push(`${endpoint}: ${error.message}`);
        }
    }

    throw new Error(`Overpass query failed. ${errors.join("; ")}`);
}

function normalizePlaces(elements, latitude, longitude, radiusKm) {
    const places = elements
        .map(element => {
            const lat = element.lat ?? element.center?.lat;
            const lon = element.lon ?? element.center?.lon;
            const name = element.tags?.["name:en"] || element.tags?.name;

            if (typeof name !== "string" || lat == null || lon == null) return null;

            const distance = distanceKm(latitude, longitude, lat, lon);
            if (distance > radiusKm) return null;

            return {
                name,
                longitude: lon,
                latitude: lat,
                placeType: element.tags.place,
                distance
            };
        })
        .filter(Boolean)
        .sort((a, b) => a.distance - b.distance);

    const uniquePlaces = [];
    const seen = new Set();
    for (const place of places) {
        const key = place.name.toLocaleLowerCase("en");
        if (!seen.has(key)) {
            seen.add(key);
            uniquePlaces.push(place);
        }
    }
    return uniquePlaces;
}

async function findNearbyTowns(latitude, longitude) {
    for (const radiusKm of SEARCH_RADII_KM) {
        const elements = await queryOverpass(buildQuery(latitude, longitude, radiusKm));
        const towns = normalizePlaces(elements, latitude, longitude, radiusKm);
        if (towns.length >= TOWN_LIMIT) return towns.slice(0, TOWN_LIMIT);
        if (radiusKm === SEARCH_RADII_KM[SEARCH_RADII_KM.length - 1]) return towns;
    }
    return [];
}

async function getDrivingDistanceMatrix(towns) {
    const coordinates = towns
        .map(town => `${town.longitude},${town.latitude}`)
        .join(";");
    const url = new URL(`https://router.project-osrm.org/table/v1/driving/${coordinates}`);
    url.searchParams.set("annotations", "distance");

    const response = await fetch(url, {
        headers: { "Accept": "application/json" },
        signal: AbortSignal.timeout(30000)
    });
    if (!response.ok) {
        throw new Error(`Routing service failed: HTTP ${response.status}`);
    }

    const data = await response.json();
    if (
        data.code !== "Ok" ||
        !Array.isArray(data.distances) ||
        data.distances.length !== towns.length ||
        data.distances.some(row => !Array.isArray(row) || row.length !== towns.length)
    ) {
        throw new Error(`Routing service returned an invalid distance matrix: ${data.message || data.code}`);
    }
    return data.distances;
}

async function main() {
    const { longitude, latitude } = await getCoordinates();
    const towns = await findNearbyTowns(latitude, longitude);

    if (towns.length === 0) {
        throw new Error("No mapped towns or communities were found within 150 km.");
    }

    towns.forEach(town => {
        town.shelterCapacity = randomInt(MAX_SHELTER_CAPACITY + 1);
    });

    const drivingDistances = await getDrivingDistanceMatrix(towns);
    const lines = [
        `Nearby towns and communities for input longitude ${longitude}, latitude ${latitude}:`,
        "Source: OpenStreetMap contributors (openstreetmap.org)",
        ""
    ];

    towns.forEach((town, index) => {
        lines.push(
            `${index + 1}. ${town.name} (${town.placeType})`,
            `   Longitude: ${town.longitude}`,
            `   Latitude: ${town.latitude}`,
            `   Shelter capacity: ${town.shelterCapacity} people`,
            ""
        );
    });

    lines.push(
        "Pairwise distances between towns:",
        "Driving distances use the OSRM driving route and OpenStreetMap road data.",
        ""
    );

    for (let i = 0; i < towns.length; i++) {
        for (let j = i + 1; j < towns.length; j++) {
            const roadDistanceMeters = drivingDistances[i][j];
            lines.push(
                `${towns[i].name} to ${towns[j].name}`,
                `   Straight-line: ${distanceKm(
                    towns[i].latitude,
                    towns[i].longitude,
                    towns[j].latitude,
                    towns[j].longitude
                ).toFixed(1)} km`,
                `   Driving route: ${roadDistanceMeters == null
                    ? "No driving route found"
                    : `${Math.round(roadDistanceMeters).toLocaleString("en-CA")} m (${(roadDistanceMeters / 1000).toFixed(2)} km)`}`,
                ""
            );
        }
    }

    if (towns.length < TOWN_LIMIT) {
        lines.push(`Only ${towns.length} mapped communities were found within 150 km.`);
    }

    fs.writeFileSync(OUTPUT_FILE, `${lines.join("\n")}\n`, "utf8");
    console.log(`Found ${towns.length} nearby towns/communities. Saved coordinates to ${OUTPUT_FILE}.`);
}

main().catch(error => {
    console.error(`Error finding towns: ${error.message}`);
    process.exitCode = 1;
});