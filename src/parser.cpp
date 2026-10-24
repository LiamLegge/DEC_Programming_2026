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
#include <regex>
#include <sstream>
#include <stdexcept>

namespace {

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

bool isKnownKey(const std::string& key) {
    static const std::vector<std::string> keys = {
        "NODES", "LOCATIONS", "SHELTERS", "SHELTER_CAPACITIES", "POPULATIONS", "POPULATION",
        "VEHICLE_OCCUPANCY", "IDEAL_EVACUATION_TIME", "IDEAL_TIME", "EVACUATION_POPULATION",
        "TOTAL_POPULATION", "CLOSED_SHELTERS", "ROADS", "EVENTS", "DYNAMIC_EVENTS", "CAR_ACCESS",
        "EMS_VEHICLES_PER_SHELTER", "EMS_VEHICLE_CAPACITY", "EMS_LOAD_TIME"};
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

    // An explicit percentage overrides the default for the named condition.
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

    enum class Section { None, Roads, Events } section = Section::None;
    int commentEventTime = -1;  // set by "# DYNAMIC EVENTS AT T=30 MINS:"
    int declaredNodes = -1;
    std::vector<std::pair<std::string, double>> pendingPops, pendingCaps;
    std::vector<std::string> pendingClosed;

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
                double occ;
                if (toDouble(value, occ) && occ > 0) sc.occupancy = occ;
                else sc.warnings.push_back("Invalid VEHICLE_OCCUPANCY '" + value + "'; using 2.5.");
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

    // Apply attribute lists now that every location is known.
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
