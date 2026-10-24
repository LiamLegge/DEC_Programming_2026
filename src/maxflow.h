// maxflow.h - Static network analysis: bottleneck roads and a lower bound.
//
// Treats every road as a pipe of capacity (veh/hr x condition factor) in both
// directions, connects a super-source to every zone that must send vehicles
// and every open shelter to a super-sink, and computes the maximum flow
// (Dinic's algorithm). The minimum cut names the roads that limit the whole
// evacuation, and flow rate gives a bound no plan can beat. Only car traffic
// counts toward the flow; EMS adds its own round-trip bound.
#pragma once

#include <vector>

#include "model.h"

struct FlowAnalysis {
    double maxFlowVehHr = 0;      // most vehicles per hour that can reach shelters
    std::vector<int> cutRoads;    // road indices on the minimum cut (the bottleneck)
    long long vehicles = 0;       // cars that must travel
    double flowBoundMin = 0;      // vehicles / max flow, in minutes
    int travelBoundMin = 0;       // longest shortest-path car trip any zone must make
    int emsBoundMin = 0;          // longest base -> pickup -> shelter EMS run, plus loading
    double emsFleetBoundMin = 0;  // minimum total van-minutes of all runs / number of vans
    double lowerBoundMin = 0;     // maximum of flow, travel, EMS-run and fleet bounds
    std::vector<int> unreachable; // zones with no open road path to an open shelter
};

// roadFactor[r] is the condition multiplier to assume for road r;
// shelterOpen[n] says whether node n can accept evacuees. This is a static
// estimate, not the minute-by-minute capacity reservation used by Planner.
FlowAnalysis analyzeNetwork(const Scenario& sc, const std::vector<double>& roadFactor,
                            const std::vector<bool>& shelterOpen);

// Max flow from one zone into the open shelters (other than the zone itself).
// With unitRoads every road counts 1, so the result is the number of
// edge-disjoint exit routes: how many roads must fail to cut the zone off.
// Otherwise, the result is the zone's solo vehicle throughput in veh/hr.
double zoneExitFlow(const Scenario& sc, const std::vector<double>& roadFactor, const std::vector<bool>& shelterOpen,
                    int zone, bool unitRoads);
