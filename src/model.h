// model.h - Core data types describing one evacuation scenario.
//
// A scenario is a road network (nodes + undirected roads), the people who
// must leave, the shelters that can take them, and any events that change
// conditions while the evacuation is running.
#pragma once

#include <cmath>
#include <map>
#include <string>
#include <vector>

// What kind of change an event makes.
enum class EventType {
    RoadCondition,    // a road's capacity multiplier changes (Closed, Reduced, ...)
    ShelterClosure,   // a shelter stops accepting new arrivals
    PopulationChange  // additional residents appear at a node and must evacuate
};

// One undirected road between two nodes. The planner handles direction when it
// reserves capacity; the scenario stores each physical road only once.
struct Road {
    std::string id;           // as written in the input, e.g. "A-C"
    int a = -1, b = -1;       // node indices of the two ends
    double distanceKm = 0;    // informational only
    double capacityVehHr = 0; // nominal capacity under Normal conditions
    int travelMin = 0;        // free-flow travel time in minutes
    double initialFactor = 1; // condition multiplier at t = 0 (1 = Normal, 0 = Closed)
    bool oneWay = false;      // traffic may only travel from a to b
    std::string initialCondition = "Normal";
};

// A change that happens at a given minute of the evacuation. `value` is a
// condition multiplier for road events and a people count for population events.
struct Event {
    int time = 0;             // minutes after the evacuation starts
    EventType type = EventType::RoadCondition;
    std::string target;       // road id, shelter name or node name
    double value = 0;         // new capacity factor, or number of added people
    std::string label;        // human-readable condition, e.g. "Reduced (50%)"
};

// Everything read from one input file. All per-node vectors use the same index
// order as `nodes`, while nodeIndex provides the reverse name-to-index lookup.
struct Scenario {
    std::string name;                     // input file name, for the report
    std::vector<std::string> nodes;       // node names, index = node id
    std::map<std::string, int> nodeIndex; // name -> node id
    std::vector<bool> isShelter;              // whether a node accepts arrivals
    std::vector<long long> shelterCapacity;   // bed capacity in people
    std::vector<bool> shelterClosed;          // closed before the evacuation starts
    std::vector<long long> population;        // people at each node at t = 0
    // Residents coordinate rides through the alert app, so every car leaves full.
    double occupancy = 6.0;                 // people per car (team assumption, CAR_OCCUPANCY)
    double fileOccupancy = -1;              // VEHICLE_OCCUPANCY from the file, -1 if absent (reported only)
    int idealTimeMin = -1;                  // target completion time, -1 if not given
    long long declaredTotal = -1;           // EVACUATION_POPULATION, -1 if not given

    // Residents without a car wait for emergency services (EMS) vans that
    // are stationed at the shelters.
    double carAccess = 0.85;                // share of residents who leave by car
    int emsPerShelter = 2;                  // EMS vans based at each open shelter
    int emsCapacity = 10;                   // passengers per EMS van
    int emsLoadMin = 5;                     // minutes to load a van at a pickup

    // Some cars carry a tent, so the shelter they reach needs fewer beds.
    double tentCarShare = 0.10;             // share of cars carrying a tent
    int tentCapacity = 4;                   // people each tent sleeps (owner included)

    std::vector<double> longitude, latitude; // NaN when the input gives no coordinates
    std::vector<int> emsStationed;            // extra EMS vans based at a node (EMS_STATIONED)

    // People in a group of `people` who need an EMS pickup (rounded up, so
    // rounding never assigns someone who needs help to the car group).
    long long emsShare(long long people) const {
        double need = people * (1.0 - carAccess);
        long long n = static_cast<long long>(need);
        if (need - n > 1e-9) ++n;
        return n;
    }
    std::vector<Road> roads;
    std::vector<Event> events;
    std::vector<std::string> warnings;      // parser notes surfaced in the report

    // Returns the id of a node, adding it with default attributes when `create`
    // is true. Returns -1 for an unknown name when `create` is false.
    int nodeId(const std::string& nodeName, bool create) {
        auto it = nodeIndex.find(nodeName);
        if (it != nodeIndex.end()) return it->second;
        if (!create) return -1;
        int id = static_cast<int>(nodes.size());
        nodes.push_back(nodeName);
        nodeIndex[nodeName] = id;
        isShelter.push_back(false);
        shelterCapacity.push_back(0);
        shelterClosed.push_back(false);
        population.push_back(0);
        longitude.push_back(std::nan(""));
        latitude.push_back(std::nan(""));
        emsStationed.push_back(0);
        return id;
    }

    // Finds a road by id in either direction ("A-C" also matches "C-A").
    // Returns -1 if the scenario contains no such physical road.
    int roadIndex(const std::string& roadId) const {
        for (size_t i = 0; i < roads.size(); ++i) {
            const Road& r = roads[i];
            if (r.id == roadId) return static_cast<int>(i);
            if (nodes[r.b] + "-" + nodes[r.a] == roadId) return static_cast<int>(i);
        }
        return -1;
    }
};
