// demo_export.cpp - Precomputes everything docs/demo.html animates for the
// research-mode and live-comparison slides, and writes it as a JS data file.
//
//   g++ -std=c++17 -O2 -static -Isrc -o demo_export tools/demo_export.cpp \
//       src/advisor.cpp src/maxflow.cpp src/parser.cpp src/planner.cpp \
//       src/report.cpp src/risk.cpp src/simulate.cpp
//   ./demo_export scenarios/bridgewater/bridgewater.txt docs/data/bridgewater_runs.js [vans per zone] [zones]
//
// 1. Research: plan 30 seeded disasters of each type with the plain planner
//    and record what failed and who was stranded, by zone and road.
// 2. Suggestions: pre-position 2 extra EMS vans in the two most at-risk zones
//    and learn risk-aware weights (risk.cpp) on that improved scenario.
// 3. Held-out test on disasters research never saw: plain planner, planner
//    with the research suggestions, and the same with perfect information
//    (every event known from t = 0). The test wildfire where research helps
//    most is exported in full so the demo can replay it vehicle by vehicle.
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "advisor.h"
#include "parser.h"
#include "planner.h"
#include "risk.h"
#include "simulate.h"

namespace {

const std::vector<std::string> TYPES = {"wildfire", "flood", "hurricane"};
const uint32_t RESEARCH_SEED = 2026, TEST_SEED = 9090;
const int RESEARCH_RUNS = 30, TEST_RUNS = 15, HORIZON = 180;
int STATION_ZONES = 2, STATION_VANS = 2;  // overridable from the command line

std::string q(const std::string& s) {
    std::string o = "\"";
    for (char c : s) o += (c == '"' || c == '\\') ? std::string("\\") + c : std::string(1, c);
    return o + "\"";
}

struct Outcome {
    long long stranded = 0;
    int finish = 0;
    std::vector<long long> zoneStranded;  // per node
};

Outcome evaluate(const Scenario& sc, const PlannerOptions& opt, PlanResult* keep = nullptr) {
    Planner p(sc, opt);
    PlanResult res = p.run();
    Outcome o;
    o.finish = res.completionMin;
    o.zoneStranded.assign(sc.nodes.size(), 0);
    for (const ZoneAdvice& a : adviseZones(sc, opt, p, res, false)) {
        o.zoneStranded[a.node] += a.stranded;
        o.stranded += a.stranded;
    }
    if (keep) *keep = res;
    return o;
}

void writeEvents(std::ostream& out, const Scenario& base, const std::vector<Event>& events) {
    out << "[";
    for (size_t i = 0; i < events.size(); ++i) {
        const Event& e = events[i];
        if (i) out << ",";
        if (e.type == EventType::RoadCondition)
            out << "{\"t\":" << e.time << ",\"road\":" << base.roadIndex(e.target) << ",\"f\":" << e.value << ",\"label\":" << q(e.label) << "}";
        else
            out << "{\"t\":" << e.time << ",\"shelter\":" << base.nodeIndex.at(e.target) << ",\"label\":" << q(e.label) << "}";
    }
    out << "]";
}

void writeLegs(std::ostream& out, const std::vector<Leg>& legs) {
    out << "[";
    for (size_t i = 0; i < legs.size(); ++i)
        out << (i ? "," : "") << "[" << legs[i].from << "," << legs[i].to << "," << legs[i].enter << "," << legs[i].exit << "]";
    out << "]";
}

// One plan in replay form: car groups and EMS runs with their timed legs.
void writePlan(std::ostream& out, const PlanResult& r, const Outcome& o) {
    out << "{\"finish\":" << o.finish << ",\"stranded\":" << o.stranded << ",\"cars\":[";
    for (size_t i = 0; i < r.committed.size(); ++i) {
        const Convoy& c = r.committed[i];
        out << (i ? "," : "") << "{\"o\":" << c.origin << ",\"v\":" << c.vehicles << ",\"p\":" << c.people
            << ",\"s\":" << c.shelter << ",\"a\":" << c.arrival << ",\"legs\":";
        writeLegs(out, c.legs);
        out << "}";
    }
    out << "],\"ems\":[";
    for (size_t i = 0; i < r.emsTrips.size(); ++i) {
        const EmsTrip& t = r.emsTrips[i];
        out << (i ? "," : "") << "{\"z\":" << t.zone << ",\"p\":" << t.people << ",\"s\":" << t.shelter << ",\"a\":" << t.arrival
            << ",\"stranded\":" << (t.stranded ? "true" : "false") << ",\"pick\":[" << t.pickupStart << "," << t.pickupDone << "],\"in\":";
        writeLegs(out, t.inbound);
        out << ",\"out\":";
        writeLegs(out, t.outbound);
        out << "}";
    }
    out << "],\"zoneStranded\":[";
    for (size_t i = 0; i < o.zoneStranded.size(); ++i) out << (i ? "," : "") << o.zoneStranded[i];
    out << "]}";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "usage: demo_export <scenario.txt> <out.js> [vans per zone] [zones]\n"; return 1; }
    if (argc > 3) STATION_VANS = std::atoi(argv[3]);
    if (argc > 4) STATION_ZONES = std::atoi(argv[4]);
    Scenario base = parseScenario(argv[1]);
    const int n = static_cast<int>(base.nodes.size()), m = static_cast<int>(base.roads.size());
    PlannerOptions plain;
    std::ostringstream js;
    js << "window.BRIDGEWATER_RUNS = {\n\"nodes\":[";
    for (int i = 0; i < n; ++i) js << (i ? "," : "") << q(base.nodes[i]);
    js << "],\"roads\":[";
    for (int r = 0; r < m; ++r) js << (r ? "," : "") << "[" << base.roads[r].a << "," << base.roads[r].b << "," << q(base.roads[r].id) << "]";
    js << "],\n";

    // 1. Research mode.
    std::vector<double> zoneStrandedMean(n, 0), zoneStrandedRuns(n, 0), roadClosed(m, 0), shelterLost(n, 0);
    js << "\"research\":[";
    int total = 0;
    for (int ti = 0; ti < 3; ++ti) {
        for (int run = 0; run < RESEARCH_RUNS; ++run, ++total) {
            Scenario sc = base;
            std::string desc;
            sc.events = generateDisaster(base, TYPES[ti], runSeed(RESEARCH_SEED, ti, run), HORIZON, desc);
            Outcome o = evaluate(sc, plain);
            for (int z = 0; z < n; ++z) { zoneStrandedMean[z] += o.zoneStranded[z]; zoneStrandedRuns[z] += o.zoneStranded[z] > 0; }
            for (const Event& e : sc.events) {
                if (e.type == EventType::RoadCondition && e.value <= 0) roadClosed[base.roadIndex(e.target)] += 1;
                if (e.type == EventType::ShelterClosure) shelterLost[base.nodeIndex.at(e.target)] += 1;
            }
            js << (total ? ",\n" : "\n") << "{\"type\":" << q(TYPES[ti]) << ",\"desc\":" << q(desc) << ",\"stranded\":" << o.stranded
               << ",\"finish\":" << o.finish << ",\"events\":";
            writeEvents(js, base, sc.events);
            js << "}";
        }
        std::cerr << TYPES[ti] << " research done\n";
    }
    js << "],\n\"zoneRisk\":[";
    for (int z = 0; z < n; ++z)
        js << (z ? "," : "") << "{\"mean\":" << zoneStrandedMean[z] / total << ",\"share\":" << zoneStrandedRuns[z] / total << "}";
    js << "],\"roadClosed\":[";
    for (int r = 0; r < m; ++r) js << (r ? "," : "") << roadClosed[r] / total;
    js << "],\"shelterLost\":[";
    for (int i = 0; i < n; ++i) js << (i ? "," : "") << shelterLost[i] / total;
    js << "],\n";

    // 2. Suggestions: extra vans in the zones that strand the most people.
    std::vector<int> order;
    for (int z = 0; z < n; ++z) if (base.population[z] > 0) order.push_back(z);
    std::sort(order.begin(), order.end(), [&](int a, int b) { return zoneStrandedMean[a] > zoneStrandedMean[b]; });
    Scenario improved = base;
    js << "\"stationed\":[";
    for (int k = 0; k < STATION_ZONES && k < static_cast<int>(order.size()); ++k) {
        improved.emsStationed[order[k]] += STATION_VANS;
        js << (k ? "," : "") << "[" << order[k] << "," << STATION_VANS << "]";
    }
    js << "],\n";
    // What tools/optimal_bound.py needs to rebuild the research scenario as an
    // LP, using the planner's own conventions for who needs EMS and car counts.
    js << "\"model\":{\"occupancy\":" << improved.occupancy << ",\"tentShare\":" << improved.tentCarShare
       << ",\"tentCap\":" << improved.tentCapacity << ",\"emsCap\":" << improved.emsCapacity << ",\"emsLoad\":" << improved.emsLoadMin
       << ",\"nodes\":[";
    for (int i = 0; i < n; ++i) {
        long long ems = improved.emsShare(improved.population[i]);
        int vans = improved.emsStationed[i] + (improved.isShelter[i] && !improved.shelterClosed[i] ? improved.emsPerShelter : 0);
        js << (i ? "," : "") << "{\"pop\":" << improved.population[i] << ",\"ems\":" << ems
           << ",\"shelter\":" << (improved.isShelter[i] ? improved.shelterCapacity[i] : -1) << ",\"vans\":" << vans << "}";
    }
    js << "],\"roads\":[";
    for (int r = 0; r < m; ++r)
        js << (r ? "," : "") << "[" << improved.roads[r].a << "," << improved.roads[r].b << "," << improved.roads[r].capacityVehHr
           << "," << improved.roads[r].travelMin << "]";
    js << "]},\n";
    RiskOptions ro;
    ro.seed = RESEARCH_SEED;
    ro.learnRuns = 15; ro.tuneRuns = 8; ro.testRuns = 8;
    std::ostringstream riskReport;
    RiskModel risk = trainRiskAware(improved, plain, ro, riskReport);
    std::cerr << "risk model trained (active=" << risk.active() << ")\n";
    // Perfect information = the research planner told every event in advance,
    // so the only difference between the two is knowing the future.
    PlannerOptions withResearch = plain;
    if (risk.active()) withResearch.risk = &risk;
    PlannerOptions perfect = withResearch;
    perfect.foresight = true;
    js << "\"risk\":{\"active\":" << (risk.active() ? "true" : "false") << ",\"route\":" << risk.routeWeight
       << ",\"shelter\":" << risk.shelterWeight << ",\"ems\":" << risk.emsWeight << "},\n";

    // 3. Held-out test.
    js << "\"test\":[";
    int bestType = 0, bestRun = 0;
    double bestGain = -1e18;
    total = 0;
    for (int ti = 0; ti < 3; ++ti) {
        for (int run = 0; run < TEST_RUNS; ++run, ++total) {
            std::string desc;
            std::vector<Event> ev = generateDisaster(base, TYPES[ti], runSeed(TEST_SEED, ti, run), HORIZON, desc);
            Scenario a = base, b = improved;
            a.events = ev; b.events = ev;
            Outcome o0 = evaluate(a, plain), o1 = evaluate(b, withResearch), o2 = evaluate(b, perfect);
            js << (total ? ",\n" : "\n") << "{\"type\":" << q(TYPES[ti]) << ",\"seed\":" << runSeed(TEST_SEED, ti, run)
               << ",\"plain\":[" << o0.stranded << "," << o0.finish << "],\"research\":[" << o1.stranded << "," << o1.finish
               << "],\"perfect\":[" << o2.stranded << "," << o2.finish << "],\"events\":";
            writeEvents(js, base, ev);
            js << "}";
            // A replay should show research helping and staying close to perfect information.
            double gain = (o0.stranded - o1.stranded) - 0.5 * std::max(0LL, o1.stranded - o2.stranded) + 0.05 * (o0.finish - o1.finish);
            if (TYPES[ti] == "wildfire" && gain > bestGain) { bestGain = gain; bestType = ti; bestRun = run; }
        }
        std::cerr << TYPES[ti] << " test done\n";
    }
    js << "],\n";

    // The replay.
    std::string desc;
    std::vector<Event> ev = generateDisaster(base, TYPES[bestType], runSeed(TEST_SEED, bestType, bestRun), HORIZON, desc);
    Scenario a = base, b = improved;
    a.events = ev; b.events = ev;
    PlanResult r0, r1, r2;
    Outcome o0 = evaluate(a, plain, &r0), o1 = evaluate(b, withResearch, &r1), o2 = evaluate(b, perfect, &r2);
    js << "\"live\":{\"type\":" << q(TYPES[bestType]) << ",\"test\":" << bestType * TEST_RUNS + bestRun
       << ",\"desc\":" << q(desc) << ",\"events\":";
    writeEvents(js, base, ev);
    js << ",\n\"plain\":";
    writePlan(js, r0, o0);
    js << ",\n\"research\":";
    writePlan(js, r1, o1);
    js << ",\n\"perfect\":";
    writePlan(js, r2, o2);
    js << "}\n};\n";

    std::ofstream out(argv[2]);
    out << js.str();
    std::cerr << "live " << desc << ": stranded " << o0.stranded << " / " << o1.stranded << " / " << o2.stranded
              << ", finish " << o0.finish << " / " << o1.finish << " / " << o2.finish << "\n";
    return 0;
}
