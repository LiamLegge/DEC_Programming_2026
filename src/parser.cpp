// parser.cpp - Tolerant reader for the DEC 2026 scenario file format.
//
// The sample files mix "KEY: value" lines, a ROADS: table, and dynamic events
// written only as comments ("# DYNAMIC EVENTS AT T=30 MINS:" followed by
// "# - Road C-D status changes to Closed"). Future files may differ, so the
// parser accepts small variations and records anything it had to guess.
#include "parser.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace {

// Small text-normalization helpers used by both supported input formats.
std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    std::istringstream in(s);
    while (std::getline(in, cur, sep)) {
        cur = trim(cur);
        if (!cur.empty()) out.push_back(cur);
    }
    return out;
}

bool toDouble(const std::string& s, double& out) {
    try {
        size_t used = 0;
        out = std::stod(trim(s), &used);
        return used > 0;
    } catch (...) {
        return false;
    }
}

// Strips decorations organizers have used on zone names, e.g. "ADDED_ZONE_G" -> "G".
// Matching is case-insensitive, but the node name's original case is preserved.
std::string cleanZoneName(const std::string& raw) {
    std::string name = trim(raw);
    for (const std::string prefix : {"ADDED_ZONE_", "NEW_ZONE_", "ZONE_", "ADDED_"}) {
        if (upper(name).rfind(prefix, 0) == 0 && name.size() > prefix.size())
            return name.substr(prefix.size());
    }
    return name;
}

// True for lines like "SHELTERS: A, B" (an upper-case key followed by a colon).
bool splitKeyValue(const std::string& line, std::string& key, std::string& value) {
    static const std::regex keyRe(R"(^([A-Z][A-Z0-9_ ]*[A-Z0-9_])\s*:(.*)$)");
    std::smatch m;
    if (!std::regex_match(line, m, keyRe)) return false;
    key = trim(m[1].str());
    value = trim(m[2].str());
    return true;
}

// Recognizes keys that terminate a wrapped value list instead of continuing it.
bool isKnownKey(const std::string& key) {
    static const std::vector<std::string> keys = {
        "NODES", "LOCATIONS", "SHELTERS", "SHELTER_CAPACITIES", "POPULATIONS", "POPULATION",
        "VEHICLE_OCCUPANCY", "IDEAL_EVACUATION_TIME", "IDEAL_TIME", "EVACUATION_POPULATION",
        "TOTAL_POPULATION", "CLOSED_SHELTERS", "ROADS", "EVENTS", "DYNAMIC_EVENTS", "CAR_ACCESS",
        "EMS_VEHICLES_PER_SHELTER", "EMS_VEHICLE_CAPACITY", "EMS_LOAD_TIME", "CAR_OCCUPANCY", "TENT_CAR_SHARE",
        "TENT_CAPACITY", "EMS_STATIONED"};
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

// Splits a road id such as "A-C" into its end nodes, preferring a split where
// both halves are already-known locations (allows hyphens inside names).
bool resolveRoadEnds(Scenario& sc, const std::string& id, int& a, int& b) {
    for (size_t pos = id.find('-'); pos != std::string::npos; pos = id.find('-', pos + 1)) {
        int x = sc.nodeId(trim(id.substr(0, pos)), false);
        int y = sc.nodeId(trim(id.substr(pos + 1)), false);
        if (x >= 0 && y >= 0) { a = x; b = y; return true; }
    }
    size_t pos = id.find('-');
    if (pos == std::string::npos) return false;
    std::string left = trim(id.substr(0, pos)), right = trim(id.substr(pos + 1));
    if (left.empty() || right.empty()) return false;
    for (const std::string& n : {left, right}) {
        if (sc.nodeId(n, false) < 0)
            sc.warnings.push_back("Road " + id + " references unlisted location " + n + "; added it.");
    }
    a = sc.nodeId(left, true);
    b = sc.nodeId(right, true);
    return true;
}

// Reads "A:1200, B:1500" style lists into name/number pairs.
std::vector<std::pair<std::string, double>> parsePairs(Scenario& sc, const std::string& key,
                                                       const std::string& value) {
    // Invalid entries are recorded and skipped so one malformed pair does not
    // discard the other valid pairs on the same line.
    std::vector<std::pair<std::string, double>> out;
    for (const std::string& item : split(value, ',')) {
        size_t colon = item.find(':');
        double num = 0;
        if (colon == std::string::npos || !toDouble(item.substr(colon + 1), num)) {
            sc.warnings.push_back("Could not read '" + item + "' in " + key + "; ignored.");
            continue;
        }
        out.emplace_back(cleanZoneName(item.substr(0, colon)), num);
    }
    return out;
}

// Tries to read an event out of a "# - ..." comment line or an EVENTS: row.
bool parseEventText(const std::string& text, int time, Event& ev) {
    // Try event forms in order: road condition, shelter closure, then added
    // population. `time` is supplied by the surrounding comment/section.
    std::string u = upper(text);
    std::smatch m;
    ev.time = time;

    static const std::regex roadRe(R"(ROAD\s+([A-Z0-9_]+\s*-\s*[A-Z0-9_]+))");
    if (std::regex_search(u, m, roadRe)) {
        // Recover the id with its original letter case from the same position.
        std::string id = text.substr(m.position(1), m.length(1));
        id.erase(std::remove(id.begin(), id.end(), ' '), id.end());
        size_t toPos = u.rfind(" TO ");
        std::string cond = toPos != std::string::npos ? text.substr(toPos + 4) : text;
        double factor = 1;
        std::string label;
        if (!parseCondition(cond, factor, label)) return false;
        ev.type = EventType::RoadCondition;
        ev.target = id;
        ev.value = factor;
        ev.label = label;
        return true;
    }

    static const std::regex shelterRe(R"(SHELTER\s+([A-Z0-9_]+))");
    if (std::regex_search(u, m, shelterRe) &&
        (u.find("CLOS") != std::string::npos || u.find("UNAVAILABLE") != std::string::npos)) {
        ev.type = EventType::ShelterClosure;
        ev.target = text.substr(m.position(1), m.length(1));
        ev.label = "Closed";
        return true;
    }

    static const std::regex popRe(R"((?:ZONE|NODE|LOCATION|AT)\s+([A-Z0-9_]+)\D*?(\d+))");
    if ((u.find("POPULATION") != std::string::npos || u.find("RESIDENT") != std::string::npos ||
         u.find("ADD") != std::string::npos) &&
        std::regex_search(u, m, popRe)) {
        ev.type = EventType::PopulationChange;
        ev.target = cleanZoneName(text.substr(m.position(1), m.length(1)));
        ev.value = std::stod(m[2].str());
        ev.label = "+" + m[2].str() + " people";
        return true;
    }
    return false;
}

// ---------------- Town-generator format (datainput/getTown.js) ----------------
//
//   1. Bridgewater (town)              Bridgewater to Cookville
//      Longitude: -64.519                 Driving route: 5,381 m (5.38 km)
//      Latitude: 44.377                   Estimated travel time: 4 min
//      Shelter capacity: 446 people       Random vehicle access type: Highway
//      Status: Evacuation                 Road capacity: 1800 veh/hr   (when provided)
//
// "Evacuation" towns are in danger: their residents leave and their shelters
// are not used. "Safe" towns are open shelters. Every listed pair is a
// two-way road.

// Capacity assumed from the access type until the generator lists one.
double accessTypeCapacity(const std::string& type) {
    std::string u = upper(type);
    if (u.find("HIGHWAY") != std::string::npos) return 1800;
    if (u.find("TRAIL") != std::string::npos) return 300;
    return 800;  // side road, or anything else
}

bool isGeneratorFormat(const std::vector<std::string>& lines) {
    // A numbered town heading or pairwise-distance section distinguishes the
    // town report from the key/value scenario format.
    static const std::regex townRe(R"(^\d+\.\s+.+\([A-Za-z ]+\)\s*$)");
    for (const std::string& l : lines)
        if (l.rfind("Pairwise distances between towns", 0) == 0 || l.rfind("Links between towns", 0) == 0 ||
            std::regex_match(l, townRe))
            return true;
    return false;
}

// Reads the first number in text, ignoring thousands separators.
bool firstNumber(const std::string& text, double& out) {
    static const std::regex numRe(R"(-?\d[\d,]*(?:\.\d+)?)");
    std::smatch m;
    if (!std::regex_search(text, m, numRe)) return false;
    std::string s = m.str();
    s.erase(std::remove(s.begin(), s.end(), ','), s.end());
    return toDouble(s, out);
}

void parseGeneratorFormat(Scenario& sc, const std::vector<std::string>& lines) {
    static const std::regex townRe(R"(^\d+\.\s+(.+?)\s*\(([A-Za-z ]+)\)\s*$)");
    struct Town { long long capacity = 0; long long population = -1; bool evacuate = false; };
    std::map<int, Town> towns;
    int town = -1;
    int roadIdx = -1;
    std::string accessType;
    bool roadHasCapacity = false;
    int assumedCapacity = 0, oneWayRoads = 0;
    int startNode = -1;  // newer format: "Start node: A" then "End node: B"
    // The current road's access type/capacity appears after its pair heading;
    // finalize it when the next heading begins or the file ends.
    auto finishRoad = [&]() {
        if (roadIdx >= 0 && !roadHasCapacity) {
            sc.roads[roadIdx].capacityVehHr = accessTypeCapacity(accessType);
            ++assumedCapacity;
        }
        roadIdx = -1;
        accessType.clear();
        roadHasCapacity = false;
    };

    // The report alternates numbered town records with pairwise road records.
    // `town` and `roadIdx` indicate which kind of record subsequent fields belong to.
    for (const std::string& line : lines) {
        if (line.empty()) continue;
        std::smatch m;
        if (std::regex_match(line, m, townRe)) {
            finishRoad();
            town = sc.nodeId(trim(m[1].str()), true);
            towns[town];
            continue;
        }
        size_t colon = line.find(':');
        std::string key = colon == std::string::npos ? "" : upper(trim(line.substr(0, colon)));
        std::string value = colon == std::string::npos ? "" : trim(line.substr(colon + 1));

        // Newer format: each link starts with "Start node: A" / "End node: B".
        if (key == "START NODE") {
            finishRoad();
            town = -1;
            startNode = sc.nodeId(value, false);
            if (startNode < 0) sc.warnings.push_back("Link starts at unknown town '" + value + "'; ignored.");
            continue;
        }
        if (key == "END NODE") {
            int b = sc.nodeId(value, false);
            if (startNode >= 0 && b >= 0 && b != startNode) {
                Road r;
                r.id = sc.nodes[startNode] + "-" + sc.nodes[b];
                r.a = startNode;
                r.b = b;
                sc.roads.push_back(r);
                roadIdx = static_cast<int>(sc.roads.size()) - 1;
            } else if (startNode >= 0) {
                sc.warnings.push_back("Link ends at unknown town '" + value + "'; ignored.");
            }
            startNode = -1;
            continue;
        }

        // Older format: route header "A to B" between two known towns.
        if (colon == std::string::npos) {
            for (size_t pos = line.find(" to "); pos != std::string::npos; pos = line.find(" to ", pos + 1)) {
                int a = sc.nodeId(trim(line.substr(0, pos)), false), b = sc.nodeId(trim(line.substr(pos + 4)), false);
                if (a < 0 || b < 0 || a == b) continue;
                finishRoad();
                town = -1;
                Road r;
                r.id = sc.nodes[a] + "-" + sc.nodes[b];
                r.a = a;
                r.b = b;
                sc.roads.push_back(r);
                roadIdx = static_cast<int>(sc.roads.size()) - 1;
                break;
            }
            continue;
        }

        double num = 0;
        if (roadIdx >= 0) {
            Road& r = sc.roads[roadIdx];
            if (key == "DRIVING ROUTE") {
                // "2,699 m (2.70 km)": prefer the km figure in brackets.
                size_t open = value.find('(');
                if (open != std::string::npos && firstNumber(value.substr(open), num)) r.distanceKm = num;
                else if (firstNumber(value, num)) r.distanceKm = num / 1000.0;
            } else if (key == "DRIVING DISTANCE" && firstNumber(value, num)) {
                // "26.60 km" (or metres).
                r.distanceKm = upper(value).find("KM") != std::string::npos ? num : num / 1000.0;
            } else if ((key == "ESTIMATED TRAVEL TIME" || key == "DRIVING TIME") && firstNumber(value, num)) {
                // "4 min", "0.06 hours" or "215 s": convert to whole minutes.
                std::string unit = upper(value);
                if (unit.find("HOUR") != std::string::npos || unit.find(" H") != std::string::npos) num *= 60;
                else if (unit.find("SEC") != std::string::npos || unit.find(" S") != std::string::npos) num /= 60;
                r.travelMin = std::max(1, static_cast<int>(std::lround(num)));
            } else if (key.find("ACCESS TYPE") != std::string::npos) {
                accessType = value;
            } else if (key.find("CAPACITY") != std::string::npos && firstNumber(value, num) && num >= 0) {
                r.capacityVehHr = num;
                roadHasCapacity = true;
            } else if (key == "CONDITION") {
                if (!parseCondition(value, r.initialFactor, r.initialCondition))
                    sc.warnings.push_back("Unknown condition '" + value + "' on road " + r.id + "; assumed Normal.");
            } else if (key == "BIDIRECTIONAL" && upper(value) == "FALSE") {
                r.oneWay = true;  // only from the start node to the end node
                ++oneWayRoads;
            }
        } else if (town >= 0) {
            Town& tw = towns[town];
            if (key == "LONGITUDE" && toDouble(value, num)) sc.longitude[town] = num;
            else if (key == "LATITUDE" && toDouble(value, num)) sc.latitude[town] = num;
            else if (key == "SHELTER CAPACITY" && firstNumber(value, num)) tw.capacity = std::llround(num);
            else if (key == "POPULATION" && firstNumber(value, num)) tw.population = std::llround(num);
            else if (key == "STATUS") {
                // "Evacuation" or "Unsafe": residents leave; "Safe": an open shelter.
                std::string u = upper(value);
                tw.evacuate = u.find("EVAC") != std::string::npos || u.find("UNSAFE") != std::string::npos ||
                              u.find("DANGER") != std::string::npos;
            }
        }
    }
    finishRoad();

    // Status determines whether a town contributes evacuation demand or
    // accepts evacuees. Older generated inputs may omit population, so their
    // listed capacity is used as a clearly reported placeholder.
    int placeholders = 0;
    for (auto& [id, tw] : towns) {
        if (tw.evacuate) {
            if (tw.population < 0) { tw.population = tw.capacity; ++placeholders; }
            sc.population[id] = tw.population;
        } else {
            sc.isShelter[id] = true;
            sc.shelterCapacity[id] = tw.capacity;
        }
    }
    if (placeholders > 0)
        sc.warnings.push_back(std::to_string(placeholders) + " evacuating town(s) list no population; used each town's "
                              "shelter capacity as a placeholder population.");
    if (assumedCapacity > 0)
        sc.warnings.push_back(std::to_string(assumedCapacity) + " road(s) list no capacity; assumed from the access type "
                              "(Highway 1800, Side road 800, Trail 300 veh/hr).");
    if (oneWayRoads > 0)
        sc.warnings.push_back(std::to_string(oneWayRoads) + " road(s) are one-way (Bidirectional: false); traffic only "
                              "uses them from start node to end node.");
}

}  // namespace

bool parseCondition(const std::string& text, double& factor, std::string& label) {
    std::string u = upper(trim(text));
    static const std::regex pctRe(R"((\d+(?:\.\d+)?)\s*%)");
    std::smatch m;
    bool hasPct = std::regex_search(u, m, pctRe);
    double pct = hasPct ? std::stod(m[1].str()) / 100.0 : -1;

    if (u.find("CLOSE") != std::string::npos) { factor = 0; label = "Closed"; }
    else if (u.find("HAZARD") != std::string::npos) { factor = 0.25; label = "Hazardous"; }
    else if (u.find("REDUC") != std::string::npos) { factor = 0.5; label = "Reduced"; }
    else if (u.find("NORMAL") != std::string::npos || u.find("OPEN") != std::string::npos) {
        factor = 1; label = "Normal";
    } else if (hasPct) { factor = pct; label = "Custom"; }
    else return false;

    // An explicit percentage overrides the default for the named condition
    // (for example, "Reduced (30%)" uses 0.30 rather than 0.50).
    if (hasPct) factor = pct;
    if (hasPct || label == "Custom") {
        std::ostringstream os;
        os << label << " (" << std::lround(factor * 100) << "%)";
        label = os.str();
    }
    return true;
} 

Scenario parseScenario(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open input file: " + path);

    Scenario sc;
    size_t slash = path.find_last_of("/\\");
    sc.name = slash == std::string::npos ? path : path.substr(slash + 1);

    // Read all lines first so values ending in ',' can continue onto the next line.
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) lines.push_back(trim(line));

    // Dispatch to the specialized reader before trying the organizer's
    // key/value grammar; the two formats describe the same model differently.
    if (isGeneratorFormat(lines)) {
        parseGeneratorFormat(sc, lines);
        if (sc.roads.empty()) throw std::runtime_error("No routes found in " + path);
        return sc;
    }

    enum class Section { None, Roads, Events } section = Section::None;
    int commentEventTime = -1;  // set by "# DYNAMIC EVENTS AT T=30 MINS:"
    int declaredNodes = -1;
    bool carOccupancySet = false;
    std::vector<std::pair<std::string, double>> pendingPops, pendingCaps, pendingStation;
    std::vector<std::string> pendingClosed;

    // Parse the legacy scenario format. Deferred lists are applied after roads
    // and locations are known so their order in the file does not matter.
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string line = lines[i];
        if (line.empty() || line.find_first_not_of("=-") == std::string::npos) continue;

        if (line[0] == '#') {
            std::string body = trim(line.substr(1));
            std::string u = upper(body);
            static const std::regex timeRe(R"(T\s*=\s*(\d+))");
            std::smatch m;
            if (u.find("EVENT") != std::string::npos && std::regex_search(u, m, timeRe)) {
                commentEventTime = std::stoi(m[1].str());
            } else if (!body.empty() && body[0] == '-' && commentEventTime >= 0) {
                int t = commentEventTime;
                if (std::regex_search(u, m, timeRe)) t = std::stoi(m[1].str());
                Event ev;
                if (parseEventText(trim(body.substr(1)), t, ev)) sc.events.push_back(ev);
                else sc.warnings.push_back("Could not interpret event comment: '" + body + "'");
            }
            continue;
        }

        std::string key, value;
        if (splitKeyValue(line, key, value)) {
            // Join continuation lines when a list ends with a trailing comma.
            while (!value.empty() && value.back() == ',' && i + 1 < lines.size() &&
                   !lines[i + 1].empty() && lines[i + 1][0] != '#') {
                std::string k2, v2;
                if (splitKeyValue(lines[i + 1], k2, v2) && isKnownKey(k2)) break;
                value += " " + lines[++i];
            }

            section = Section::None;
            if (key == "NODES") {
                double n;
                if (toDouble(value, n)) declaredNodes = static_cast<int>(n);
            } else if (key == "LOCATIONS") {
                for (const std::string& n : split(value, ',')) sc.nodeId(n, true);
            } else if (key == "SHELTERS") {
                for (const std::string& n : split(value, ',')) sc.isShelter[sc.nodeId(n, true)] = true;
            } else if (key == "SHELTER_CAPACITIES") {
                pendingCaps = parsePairs(sc, key, value);
            } else if (key == "POPULATIONS" || key == "POPULATION") {
                auto p = parsePairs(sc, key, value);
                pendingPops.insert(pendingPops.end(), p.begin(), p.end());
            } else if (key == "VEHICLE_OCCUPANCY") {
                // Recorded but not used: our assumption is full cars (CAR_OCCUPANCY).
                double occ;
                if (toDouble(value, occ) && occ > 0) sc.fileOccupancy = occ;
            } else if (key == "CAR_OCCUPANCY") {
                double occ;
                if (toDouble(value, occ) && occ > 0) { sc.occupancy = occ; carOccupancySet = true; }
                else sc.warnings.push_back("Invalid CAR_OCCUPANCY '" + value + "'; using 6.");
            } else if (key == "TENT_CAR_SHARE") {
                double a;
                if (toDouble(value, a) && a >= 0) {
                    if (value.find('%') != std::string::npos || a > 1) a /= 100.0;
                    sc.tentCarShare = std::min(1.0, a);
                } else {
                    sc.warnings.push_back("Invalid TENT_CAR_SHARE '" + value + "'; using 10%.");
                }
            } else if (key == "EMS_STATIONED") {
                pendingStation = parsePairs(sc, key, value);
            } else if (key == "TENT_CAPACITY") {
                double v;
                if (toDouble(value, v) && v >= 0) sc.tentCapacity = static_cast<int>(std::lround(v));
                else sc.warnings.push_back("Invalid TENT_CAPACITY '" + value + "'; using 4.");
            } else if (key == "IDEAL_EVACUATION_TIME" || key == "IDEAL_TIME") {
                double t;
                if (toDouble(value, t)) sc.idealTimeMin = static_cast<int>(std::lround(t));
            } else if (key == "EVACUATION_POPULATION" || key == "TOTAL_POPULATION") {
                double t;
                if (toDouble(value, t)) sc.declaredTotal = std::llround(t);
            } else if (key == "CAR_ACCESS") {
                // Accepts "85%", "85" or "0.85".
                double a;
                if (toDouble(value, a) && a >= 0) {
                    if (value.find('%') != std::string::npos || a > 1) a /= 100.0;
                    sc.carAccess = std::min(1.0, a);
                } else {
                    sc.warnings.push_back("Invalid CAR_ACCESS '" + value + "'; using 85%.");
                }
            } else if (key == "EMS_VEHICLES_PER_SHELTER" || key == "EMS_VEHICLE_CAPACITY" || key == "EMS_LOAD_TIME") {
                double v;
                if (!toDouble(value, v) || v < 0) {
                    sc.warnings.push_back("Invalid " + key + " '" + value + "'; using the default.");
                } else if (key == "EMS_VEHICLES_PER_SHELTER") {
                    sc.emsPerShelter = static_cast<int>(std::lround(v));
                } else if (key == "EMS_VEHICLE_CAPACITY") {
                    sc.emsCapacity = std::max(1, static_cast<int>(std::lround(v)));
                } else {
                    sc.emsLoadMin = static_cast<int>(std::lround(v));
                }
            } else if (key == "CLOSED_SHELTERS") {
                for (const std::string& n : split(value, ','))
                    if (upper(n) != "NONE") pendingClosed.push_back(n);
            } else if (key == "ROADS") {
                section = Section::Roads;
            } else if (key == "EVENTS" || key == "DYNAMIC_EVENTS") {
                section = Section::Events;
            } else {
                sc.warnings.push_back("Unknown key '" + key + "' ignored.");
            }
            continue;
        }

        if (section == Section::Roads) {
            // ROAD_ID, DISTANCE_KM, CAPACITY_VEH_HR, TRAVEL_TIME_MIN, CONDITION
            std::vector<std::string> f = split(line, ',');
            Road r;
            double dist, cap, tt;
            if (f.size() < 4 || !toDouble(f[1], dist) || !toDouble(f[2], cap) || !toDouble(f[3], tt) ||
                !resolveRoadEnds(sc, f[0], r.a, r.b)) {
                sc.warnings.push_back("Could not read road line '" + line + "'; ignored.");
                continue;
            }
            r.id = f[0];
            r.distanceKm = dist;
            r.capacityVehHr = cap;
            r.travelMin = static_cast<int>(std::lround(tt));
            if (f.size() >= 5) {
                std::string cond = f[4];
                for (size_t k = 5; k < f.size(); ++k) cond += "," + f[k];
                if (!parseCondition(cond, r.initialFactor, r.initialCondition))
                    sc.warnings.push_back("Unknown condition '" + cond + "' on road " + r.id + "; assumed Normal.");
            }
            sc.roads.push_back(r);
        } else if (section == Section::Events) {
            // TIME, description...   e.g. "30, Road C-D Closed" or "45, Shelter A closes"
            size_t comma = line.find(',');
            double t;
            Event ev;
            if (comma != std::string::npos && toDouble(line.substr(0, comma), t) &&
                parseEventText(trim(line.substr(comma + 1)), static_cast<int>(t), ev)) {
                sc.events.push_back(ev);
            } else {
                sc.warnings.push_back("Could not read event line '" + line + "'; ignored.");
            }
        } else {
            sc.warnings.push_back("Unrecognized line '" + line + "' ignored.");
        }
    }

    // Apply attribute lists now that every location is known. This also lets a
    // population or shelter entry add a node omitted from LOCATIONS.
    for (auto& [n, cap] : pendingCaps) {
        int id = sc.nodeId(n, true);
        sc.isShelter[id] = true;
        sc.shelterCapacity[id] = std::llround(cap);
    }
    for (auto& [n, pop] : pendingPops) {
        if (sc.nodeId(n, false) < 0)
            sc.warnings.push_back("Population zone " + n + " is not in LOCATIONS; added it as a new node.");
        sc.population[sc.nodeId(n, true)] += std::llround(pop);
    }
    for (auto& [n, vans] : pendingStation) {
        if (sc.nodeId(n, false) < 0) sc.warnings.push_back("EMS_STATIONED names unknown location " + n + "; ignored.");
        else sc.emsStationed[sc.nodeId(n, false)] += static_cast<int>(std::lround(vans));
    }
    for (const std::string& n : pendingClosed) {
        int id = sc.nodeId(n, false);
        if (id >= 0) sc.shelterClosed[id] = true;
        else sc.warnings.push_back("Closed shelter " + n + " is unknown; ignored.");
    }
    for (Event& ev : sc.events) {
        if (ev.type == EventType::PopulationChange && sc.nodeId(ev.target, false) < 0) {
            sc.warnings.push_back("Event adds people at unknown node " + ev.target + "; added it.");
            sc.nodeId(ev.target, true);
        }
    }

    if (sc.roads.empty()) throw std::runtime_error("No roads found in " + path);
    // Explain when the file's occupancy is informational and the team-level
    // car occupancy assumption is what the simulation actually uses.
    if (sc.fileOccupancy > 0 && !carOccupancySet && std::fabs(sc.fileOccupancy - sc.occupancy) > 1e-9) {
        std::ostringstream os;
        os << "VEHICLE_OCCUPANCY " << sc.fileOccupancy << " replaced by the team assumption of " << sc.occupancy
           << " people per car (riders coordinate so cars leave full); set CAR_OCCUPANCY to change it.";
        sc.warnings.push_back(os.str());
    }
    if (declaredNodes >= 0 && declaredNodes != static_cast<int>(sc.nodes.size())) {
        sc.warnings.push_back("NODES says " + std::to_string(declaredNodes) + " but " +
                              std::to_string(sc.nodes.size()) + " locations were found.");
    }
    for (size_t i = 0; i < sc.nodes.size(); ++i) {
        if (sc.isShelter[i] && sc.shelterCapacity[i] <= 0)
            sc.warnings.push_back("Shelter " + sc.nodes[i] + " has no capacity listed; treated as 0.");
    }
    if (sc.declaredTotal >= 0) {
        long long sum = 0;
        for (long long p : sc.population) sum += p;
        if (sum != sc.declaredTotal)
            sc.warnings.push_back("EVACUATION_POPULATION (" + std::to_string(sc.declaredTotal) +
                                  ") differs from the sum of POPULATIONS (" + std::to_string(sum) + ").");
    }

    // The sample dynamic file lists roads in their *post-event* state and the
    // events only in comments. If an event sets a road to the condition it is
    // already listed with, assume the road was Normal before the event.
    std::stable_sort(sc.events.begin(), sc.events.end(),
                     [](const Event& x, const Event& y) { return x.time < y.time; });
    for (const Event& ev : sc.events) {
        if (ev.type != EventType::RoadCondition || ev.time <= 0) continue;
        int r = sc.roadIndex(ev.target);
        if (r < 0) {
            sc.warnings.push_back("Event targets unknown road " + ev.target + ".");
            continue;
        }
        Road& road = sc.roads[r];
        if (std::fabs(road.initialFactor - ev.value) < 1e-9 && road.initialFactor < 1) {
            sc.warnings.push_back("Road " + road.id + " is listed as " + road.initialCondition +
                                  " and an event sets it to " + ev.label + " at T=" + std::to_string(ev.time) +
                                  "; assumed it was Normal before the event.");
            road.initialFactor = 1;
            road.initialCondition = "Normal";
        }
    }
    return sc;
}

// ---------------- Live incidents (--events FILE) ----------------

void readEventsFile(Scenario& sc, const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open events file " + path);
    std::string line;
    for (int lineNo = 1; std::getline(in, line); ++lineNo) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f = split(line, '|');
        for (std::string& s : f) s = trim(s);
        auto fail = [&](const std::string& why) {
            throw std::runtime_error("Events file line " + std::to_string(lineNo) + ": " + why);
        };
        double minute = 0;
        if (f.size() != 4 || !toDouble(f[0], minute) || minute < 0) fail("expected '<minute> | <kind> | <target> | <value>'");
        Event ev;
        ev.time = static_cast<int>(minute);
        ev.target = f[2];
        const std::string kind = upper(f[1]);
        if (kind == "ROAD") {
            int r = sc.roadIndex(f[2]);
            if (r < 0) fail("unknown road '" + f[2] + "'");
            ev.type = EventType::RoadCondition;
            ev.target = sc.roads[r].id;
            if (!parseCondition(f[3], ev.value, ev.label)) fail("unknown road condition '" + f[3] + "'");
        } else if (kind == "SHELTER") {
            int s = sc.nodeId(f[2], false);
            if (s < 0 || !sc.isShelter[s]) fail("unknown shelter '" + f[2] + "'");
            ev.type = EventType::ShelterClosure;
            ev.label = "Closed";
        } else if (kind == "PEOPLE") {
            if (sc.nodeId(f[2], false) < 0) fail("unknown node '" + f[2] + "'");
            if (!toDouble(f[3], ev.value) || ev.value < 1) fail("expected a number of people, got '" + f[3] + "'");
            ev.type = EventType::PopulationChange;
            ev.label = "+" + std::to_string(static_cast<long>(ev.value)) + " people";
        } else {
            fail("unknown kind '" + f[1] + "' (use road, shelter or people)");
        }
        sc.events.push_back(ev);
    }
    std::stable_sort(sc.events.begin(), sc.events.end(),
                     [](const Event& x, const Event& y) { return x.time < y.time; });
}
