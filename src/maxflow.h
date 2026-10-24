// maxflow.h - Static network analysis: bottleneck roads and a lower bound.
//
// Treats every road as a pipe of capacity (veh/hr x condition factor) in both
// directions, connects a super-source to every zone that must send vehicles
// and every open shelter to a super-sink, and computes the maximum flow
// (Dinic's algorithm). The minimum cut names the roads that limit the whole
// evacuation, and flow rate gives a bound no plan can beat.
#pragma once

#include <vector>

#include "model.h"

struct FlowAnalysis {
    double maxFlowVehHr = 0;      // most vehicles per hour that can reach shelters
    std::vector<int> cutRoads;    // road indices on the minimum cut (the bottleneck)
    long long vehicles = 0;       // vehicles that must travel
    double flowBoundMin = 0;      // vehicles / max flow, in minutes
    int travelBoundMin = 0;       // longest shortest-path trip any zone must make
    double lowerBoundMin = 0;     // max of the two bounds above
    std::vector<int> unreachable; // zones with no open road path to an open shelter
};

// roadFactor[r] is the condition multiplier to assume for road r;
// shelterOpen[n] says whether node n can accept evacuees.
FlowAnalysis analyzeNetwork(const Scenario& sc, const std::vector<double>& roadFactor,
                            const std::vector<bool>& shelterOpen);
