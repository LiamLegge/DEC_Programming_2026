const fs = require("node:fs");
const { randomInt } = require("node:crypto");
const readline = require("node:readline/promises");
const { stdin, stdout } = require("node:process");

const OUTPUT_FILE = "nearby_towns.txt";
const TOWN_LIMIT = 10;
const MAX_SHELTER_CAPACITY = 2000;
const MIN_TOWN_SPACING_KM = 15;
const TOWN_STATUSES = ["Safe", "Unsafe"];
const SEARCH_RADII_KM = [150];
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

// Greedy pass: places are already sorted by distance from the input point.
function enforceMinimumSpacing(places, minSpacingKm) {
    const spaced = [];
    for (const place of places) {
        const farEnough = spaced.every(kept =>
            distanceKm(kept.latitude, kept.longitude, place.latitude, place.longitude) >= minSpacingKm
        );
        if (farEnough) spaced.push(place);
    }
    return spaced;
}

// Realistic capacity (vehicles/hour) based on the route's average speed.
function randomRoadCapacity(distanceMeters, durationSeconds) {
    const averageKmh = durationSeconds > 0 ? (distanceMeters / 1000) / (durationSeconds / 3600) : 0;
    if (averageKmh >= 80) return randomInt(1500, 2001);
    if (averageKmh >= 60) return randomInt(800, 1501);
    if (averageKmh >= 40) return randomInt(400, 801);
    return randomInt(100, 401);
}

const POPULATION_RANGES = {
    town: [3000, 50000],
    village: [300, 3000],
    hamlet: [50, 500],
    locality: [10, 300]
};

function randomPopulation(placeType) {
    const [min, max] = POPULATION_RANGES[placeType] || POPULATION_RANGES.locality;
    return randomInt(min, max + 1);
}

async function findNearbyTowns(latitude, longitude) {
    for (const radiusKm of SEARCH_RADII_KM) {
        const elements = await queryOverpass(buildQuery(latitude, longitude, radiusKm));
        const towns = enforceMinimumSpacing(
            normalizePlaces(elements, latitude, longitude, radiusKm),
            MIN_TOWN_SPACING_KM
        );
        if (towns.length >= TOWN_LIMIT) return towns.slice(0, TOWN_LIMIT);
        if (radiusKm === SEARCH_RADII_KM[SEARCH_RADII_KM.length - 1]) return towns;
    }
    return [];
}

async function getDrivingRouteMatrix(towns) {
    const coordinates = towns
        .map(town => `${town.longitude},${town.latitude}`)
        .join(";");
    const url = new URL(`https://router.project-osrm.org/table/v1/driving/${coordinates}`);
    url.searchParams.set("annotations", "distance,duration");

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
        !Array.isArray(data.durations) ||
        data.distances.length !== towns.length ||
        data.durations.length !== towns.length ||
        data.distances.some(row => !Array.isArray(row) || row.length !== towns.length) ||
        data.durations.some(row => !Array.isArray(row) || row.length !== towns.length)
    ) {
        throw new Error(`Routing service returned invalid distance or duration matrices: ${data.message || data.code}`);
    }
    return { distances: data.distances, durations: data.durations };
}

function formatDurationHours(seconds) {
    return (seconds / 3600).toFixed(2);
}

function startSpinner(message) {
    if (!stdout.isTTY) return () => {};

    const frames = ["⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"];
    let frame = 0;
    stdout.write("\x1b[?25l");
    const timer = setInterval(() => {
        stdout.write(`\r${frames[frame++ % frames.length]} ${message}`);
    }, 80);

    return () => {
        clearInterval(timer);
        stdout.write("\r\x1b[K\x1b[?25h");
    };
}

async function main() {
    const { longitude, latitude } = await getCoordinates();
    const stopSpinner = startSpinner("Finding towns and calculating routes...");
    try {
        await generate(longitude, latitude);
    } finally {
        stopSpinner();
    }
}

async function generate(longitude, latitude) {
    const towns = await findNearbyTowns(latitude, longitude);

    if (towns.length === 0) {
        throw new Error("No mapped towns or communities were found within 150 km.");
    }

    towns.forEach(town => {
        town.shelterCapacity = randomInt(MAX_SHELTER_CAPACITY + 1);
        town.population = randomPopulation(town.placeType);
        town.status = TOWN_STATUSES[randomInt(TOWN_STATUSES.length)];
    });

    const drivingRoutes = await getDrivingRouteMatrix(towns);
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
            `   Population: ${town.population} people`,
            `   Status: ${town.status}`,
            ""
        );
    });

    lines.push(
        "Links between towns:",
        "Driving distance and time use OSRM and OpenStreetMap road data.",
        "Road capacity is randomly generated within realistic ranges based on average route speed.",
        ""
    );

    for (let i = 0; i < towns.length; i++) {
        for (let j = i + 1; j < towns.length; j++) {
            const roadDistanceMeters = drivingRoutes.distances[i][j];
            const routeDurationSeconds = drivingRoutes.durations[i][j];
            const routeAvailable = roadDistanceMeters != null && routeDurationSeconds != null;
            lines.push(
                `Start node: ${towns[i].name}`,
                `End node: ${towns[j].name}`,
                `   Driving distance: ${routeAvailable ? `${(roadDistanceMeters / 1000).toFixed(2)} km` : "No driving route found"}`,
                `   Straight-line distance: ${distanceKm(
                    towns[i].latitude,
                    towns[i].longitude,
                    towns[j].latitude,
                    towns[j].longitude
                ).toFixed(2)} km`,
                `   Driving time: ${routeAvailable ? `${formatDurationHours(routeDurationSeconds)} hours` : "Unavailable"}`,
                `   Road capacity: ${routeAvailable ? `${randomRoadCapacity(roadDistanceMeters, routeDurationSeconds)} cars per hour` : "Unavailable"}`,
                `   Bidirectional: ${randomInt(2) === 1}`,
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