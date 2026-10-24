// advisor.h - Preventative measures: which zones look bad in this plan, and
// what to do about it before (and during) the next emergency.
//
// For every zone people leave from, the advisor measures how exposed it is
// (independent exit routes, its own throughput, when its last resident is
// safe, how long its cars queue, how often its exit roads must run two-way)
// and grades it HIGH / MEDIUM / LOW. Recommendations are tested, not guessed:
// "station EMS vans here" is checked by re-running the planner with the vans
// based in the zone and reporting the change.
#pragma once

#include <string>
#include <vector>

#include "model.h"
#include "planner.h"

struct ZoneAdvice {
    // Plan outcomes attributed to this origin zone.
    int node = -1;
    long long people = 0, cars = 0, emsPeople = 0, stranded = 0;

    // Network resilience and observed plan performance.
    int exits = 0;            // edge-disjoint routes to an open shelter, t = 0 network
    int exitsAfter = 0;       // the same after every event
    double soloFlowVehHr = 0; // most cars per hour this zone alone can send to shelters
    int carsDoneMin = -1;     // last car from this zone reaches a shelter (-1: none)
    int emsDoneMin = -1;      // last EMS drop-off for this zone (-1: none)
    double meanCarWaitMin = 0;// average wait at the origin for road space
    int twoWayMinutes = 0;    // minutes this zone's roads ran in both directions
    std::string risk;         // "HIGH", "MEDIUM" or "LOW"
    std::vector<std::string> reasons;
    std::vector<std::string> actions;

    // What-if: extra EMS vans based in this zone from the start (0 = not tried).
    int stationVans = 0;
    int whatIfCompletionMin = -1, whatIfEmsDoneMin = -1, whatIfTwoWayMinutes = -1;
    long long whatIfStranded = -1;
};

// Builds per-zone risk explanations and practical recommendations from one
// completed plan. `whatIf = false` skips the extra planner runs used to test
// whether pre-positioning EMS vans would help (used by disaster simulations).
std::vector<ZoneAdvice> adviseZones(const Scenario& sc, const PlannerOptions& opt, const Planner& planner,
                                    const PlanResult& plan, bool whatIf = true);
