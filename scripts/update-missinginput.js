// Syncs missinginput.txt with the towns listed in input.txt.
// Existing entries are kept, new towns get random sample values, removed towns are dropped.
// Use --reset to regenerate every entry.
const fs = require("node:fs");
const path = require("node:path");
const { randomInt } = require("node:crypto");

const ROOT = path.join(__dirname, "..");
const INPUT_FILE = path.join(ROOT, "input.txt");
const MISSING_FILE = path.join(ROOT, "missinginput.txt");

function parseTowns(source) {
    const towns = [];
    const townPattern = /^\s*\d+\.\s+(.+?)\s+\(([^)]+)\)\s*$/gm;
    let match;

    while ((match = townPattern.exec(source))) {
        const end = source.indexOf("\n\n", townPattern.lastIndex);
        const block = source.slice(townPattern.lastIndex, end < 0 ? source.length : end);
        const capacity = block.match(/Shelter capacity:\s*(\d+)/);
        towns.push({ name: match[1], capacity: capacity ? Number(capacity[1]) : 0 });
    }
    return towns;
}

function readExisting() {
    try {
        return JSON.parse(fs.readFileSync(MISSING_FILE, "utf8"));
    } catch {
        return {};
    }
}

function indexByName(records) {
    return new Map((Array.isArray(records) ? records : []).map(record => [record.name, record]));
}

function randomStep(min, max, step) {
    return min + randomInt(Math.floor((max - min) / step) + 1) * step;
}

function formatRecords(records) {
    return records.map(record => `    ${JSON.stringify(record).replace(/([{,:])/g, "$1 ").replace("{ ", "{ ").replace("}", " }")}`).join(",\n");
}

function main() {
    const towns = parseTowns(fs.readFileSync(INPUT_FILE, "utf8"));
    if (towns.length === 0) throw new Error("No town data found in input.txt");

    const reset = process.argv.includes("--reset");
    const existing = reset ? {} : readExisting();
    const shelters = indexByName(existing.shelters);
    const nodes = indexByName(existing.nodes);
    const people = indexByName(existing.peopleByTown);
    const added = [];

    const result = { shelters: [], nodes: [], peopleByTown: [] };
    for (const town of towns) {
        const isNew = !shelters.has(town.name) && !nodes.has(town.name) && !people.has(town.name);
        if (isNew) added.push(town.name);

        const shelter = shelters.get(town.name);
        result.shelters.push({
            name: town.name,
            occupancy: shelter ? Math.min(shelter.occupancy, town.capacity) : randomInt(town.capacity + 1)
        });

        const node = nodes.get(town.name);
        result.nodes.push({
            name: town.name,
            radiusM: node ? node.radiusM : randomStep(600, 1000, 50),
            emsVehicles: node ? node.emsVehicles : randomInt(5)
        });

        const group = people.get(town.name);
        result.peopleByTown.push({
            name: town.name,
            count: group ? group.count : randomInt(5, 21),
            spreadKm: group ? group.spreadKm : randomStep(0.5, 0.9, 0.1)
        });
    }

    const output = [
        "{",
        ...Object.entries(result).map(([key, records], index, all) =>
            `  ${JSON.stringify(key)}: [\n${formatRecords(records)}\n  ]${index < all.length - 1 ? "," : ""}`
        ),
        "}"
    ].join("\n");

    fs.writeFileSync(MISSING_FILE, `${output}\n`, "utf8");
    JSON.parse(fs.readFileSync(MISSING_FILE, "utf8"));
    console.log(`Updated missinginput.txt for ${towns.length} towns (${added.length} new${reset ? ", reset" : ""}).`);
}

try {
    main();
} catch (error) {
    console.error(`Error updating missinginput.txt: ${error.message}`);
    process.exitCode = 1;
}
