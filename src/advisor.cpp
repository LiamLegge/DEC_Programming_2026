// advisor.cpp - Preventative measures. See advisor.h.
#include "advisor.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <map>
#include <sstream>

#include "maxflow.h"

namespace {

// Thresholds shared by the explanatory risk rating below.
const double CRITICAL_SHARE = 0.9;  // a zone finishing in the last 10% of the plan is on the critical path
const double LONG_WAIT_MIN = 10;    // cars waiting this long on average for road space are congested
const double SLOW_CLEARANCE_MIN = 30;  // a zone needing longer than this alone has weak exit roads

struct ZoneStats {
    // Totals and timing data accumulated from each transport mode for one origin.
    long long people = 0, cars = 0, emsPeople = 0, stranded = 0;
    int carsDone = -1, emsDone = -1;
    double waitSum = 0;
    long long waitCars = 0;
};

// Combines committed, stranded, and pending EMS people into one entry per
// origin zone so the advice reflects every resident, not just completed trips.
std::map<int, ZoneStats> zoneStats(const PlanResult& plan) {
    std::map<int, ZoneStats> z;
    for (const Convoy& c : plan.committed) {
        if (c.legs.empty()) continue;  // sheltered in place: not evacuating
        ZoneStats& s = z[c.origin];
        s.people += c.people;
        s.cars += c.vehicles;
        s.carsDone = std::max(s.carsDone, c.arrival);
        s.waitSum += static_cast<double>(c.vehicles) * (c.legs.front().enter - c.start);
        s.waitCars += c.vehicles;
    }
    for (const Convoy& c : plan.stranded) {
        ZoneStats& s = z[c.origin];
        s.people += c.people;
        s.cars += c.vehicles;
        s.stranded += c.people;
    }
    for (const EmsTrip& t : plan.emsTrips) {
        ZoneStats& s = z[t.zone];
        s.people += t.people;
        s.emsPeople += t.people;
        if (t.shelter >= 0) s.emsDone = std::max(s.emsDone, t.arrival);
        else s.stranded += t.people;
    }
    for (const EmsRequest& r : plan.emsLeft) {
        ZoneStats& s = z[r.node];
        s.people += r.people;
        s.emsPeople += r.people;
        s.stranded += r.people;
    }
    return z;
}

// Counts road-minutes adjacent to a zone where both directions were used.
int twoWayMinutesAt(const Scenario& sc, const Planner& p, int node) {
    int minutes = 0;
    for (size_t r = 0; r < sc.roads.size(); ++r) {
        if (sc.roads[r].a != node && sc.roads[r].b != node) continue;
        int a = 2 * static_cast<int>(r), b = a + 1;
        int len = std::max(p.usageLength(a), p.usageLength(b));
        for (int t = 0; t < len; ++t) minutes += p.used(a, t) > 0 && p.used(b, t) > 0;
    }
    return minutes;
}

std::string exitRoads(const Scenario& sc, int node, const std::vector<double>& factor) {
    // List usable incident roads for recommendation text; this is descriptive
    // and does not attempt to name every full route to a shelter.
    std::string s;
    for (size_t r = 0; r < sc.roads.size(); ++r)
        if ((sc.roads[r].a == node || (sc.roads[r].b == node && !sc.roads[r].oneWay)) && factor[r] > 0) s += (s.empty() ? "" : ", ") + sc.roads[r].id;
    return s.empty() ? "none" : s;
}

}  // namespace

std::vector<ZoneAdvice> adviseZones(const Scenario& sc, const PlannerOptions& opt, const Planner& planner,
                                    const PlanResult& plan, bool whatIf) {
    const int n = static_cast<int>(sc.nodes.size());
    const int AFTER = INT_MAX / 8;
    std::vector<double> factor0, factorEnd;
    std::vector<bool> open0, openEnd;
    for (const Road& r : sc.roads) factor0.push_back(r.initialFactor);
    for (size_t r = 0; r < sc.roads.size(); ++r) factorEnd.push_back(planner.factorAt(static_cast<int>(r), AFTER));
    for (int i = 0; i < n; ++i) {
        open0.push_back(!sc.shelterClosed[i]);
        openEnd.push_back(planner.shelterOpenAt(i, AFTER));
    }

    // Compare the starting network with the network after all recorded events.
    std::map<int, ZoneStats> stats = zoneStats(plan);
    int latest = -1, secondLatest = -1;  // finish times, for the early-evacuation estimate
    for (const auto& [node, s] : stats) {
        int done = std::max(s.carsDone, s.emsDone);
        if (done > latest) { secondLatest = latest; latest = done; }
        else if (done > secondLatest) secondLatest = done;
    }

    std::vector<ZoneAdvice> out;
    for (const auto& [node, s] : stats) {
        ZoneAdvice a;
        a.node = node;
        a.people = s.people;
        a.cars = s.cars;
        a.emsPeople = s.emsPeople;
        a.stranded = s.stranded;
        // Unit-capacity max-flow counts edge-disjoint exits; weighted flow
        // estimates how long this zone's cars would take if routed alone.
        a.exits = static_cast<int>(std::lround(zoneExitFlow(sc, factor0, open0, node, true)));
        a.exitsAfter = static_cast<int>(std::lround(zoneExitFlow(sc, factorEnd, openEnd, node, true)));
        a.soloFlowVehHr = zoneExitFlow(sc, factor0, open0, node, false);
        a.carsDoneMin = s.carsDone;
        a.emsDoneMin = s.emsDone;
        a.meanCarWaitMin = s.waitCars > 0 ? s.waitSum / s.waitCars : 0;
        a.twoWayMinutes = twoWayMinutesAt(sc, planner, node);
        const int done = std::max(s.carsDone, s.emsDone);
        const bool critical = plan.completionMin > 0 && done >= CRITICAL_SHARE * plan.completionMin;
        const int fewestExits = std::min(a.exits, a.exitsAfter);
        const double clearance = a.soloFlowVehHr > 0 ? 60.0 * a.cars / a.soloFlowVehHr : 0;
        const std::string& name = sc.nodes[node];
        // Name the roads that still exist in the worse of the two networks.
        const std::string exits = exitRoads(sc, node, a.exitsAfter < a.exits ? factorEnd : factor0);
        std::ostringstream os;

        // ---- Why this zone is (or isn't) at risk ----
        if (s.stranded > 0) a.reasons.push_back(std::to_string(s.stranded) + " people could not be evacuated");
        if (fewestExits == 0) {
            a.reasons.push_back("no open road to any open shelter");
        } else if (fewestExits == 1) {
            a.reasons.push_back("only one independent exit route (roads out of " + name + ": " + exits + ")");
        } else if (fewestExits == 2) {
            a.reasons.push_back("only two independent exit routes");
        }
        if (fewestExits < a.exits)
            a.reasons.push_back("events cut its exit routes from " + std::to_string(a.exits) + " to " + std::to_string(a.exitsAfter));
        if (critical) {
            os.str("");
            os << "its last resident is safe at min " << done << ", near the end of the whole plan (min "
               << plan.completionMin << ")" << (s.emsDone >= s.carsDone ? ", waiting on EMS" : "");
            a.reasons.push_back(os.str());
        }
        if (a.meanCarWaitMin >= LONG_WAIT_MIN) {
            os.str("");
            os << "cars wait " << std::lround(a.meanCarWaitMin) << " min on average for road space";
            a.reasons.push_back(os.str());
        }
        if (clearance > SLOW_CLEARANCE_MIN) {
            os.str("");
            os << "its roads alone need " << std::lround(clearance) << " min to clear its " << a.cars << " cars";
            a.reasons.push_back(os.str());
        }
        // Risk is an explainable rule-based category, not a learned probability.
        bool high = s.stranded > 0 || fewestExits <= 1 || critical;
        bool medium = fewestExits == 2 || a.meanCarWaitMin >= LONG_WAIT_MIN || clearance > SLOW_CLEARANCE_MIN;
        a.risk = high ? "HIGH" : medium ? "MEDIUM" : "LOW";

        // ---- What-if: EMS vans stationed in the zone ----
        // Run a second plan only when extra local vans are relevant and the
        // zone still has a route; otherwise the what-if cannot answer the question.
        if (whatIf && (high || medium) && s.emsPeople > 0 && fewestExits > 0) {
            Scenario alt = sc;
            a.stationVans = std::max(1, sc.emsPerShelter);
            alt.emsStationed[node] += a.stationVans;
            Planner p2(alt, opt);
            PlanResult r2 = p2.run();
            std::map<int, ZoneStats> s2 = zoneStats(r2);
            a.whatIfCompletionMin = r2.completionMin;
            a.whatIfEmsDoneMin = s2[node].emsDone;
            a.whatIfTwoWayMinutes = twoWayMinutesAt(alt, p2, node);
            a.whatIfStranded = s2[node].stranded;
        }

        // ---- Recommended actions ----
        if (fewestExits == 0) {
            a.actions.push_back("Order an early evacuation while roads are still open; pre-position EMS, supplies and a "
                                "temporary shelter in " + name + " in case it is cut off.");
            a.actions.push_back("Long term: build an all-weather access road from " + name + " to the nearest safe shelter.");
        }
        if (a.stationVans > 0) {
            os.str("");
            bool helps = a.whatIfCompletionMin < plan.completionMin || (a.whatIfEmsDoneMin >= 0 && a.whatIfEmsDoneMin < s.emsDone);
            if (helps) {
                os << "Station " << a.stationVans << " EMS vans in " << name << " before an emergency: whole evacuation "
                   << plan.completionMin << " -> " << a.whatIfCompletionMin << " min, " << name << "'s EMS done "
                   << s.emsDone << " -> " << a.whatIfEmsDoneMin << " min";
                if (a.whatIfTwoWayMinutes < a.twoWayMinutes)
                    os << "; two-way minutes on its roads " << a.twoWayMinutes << " -> " << a.whatIfTwoWayMinutes
                       << " (vans already inside don't drive in against outbound traffic)";
                os << ".";
            } else {
                os << "Stationing " << a.stationVans << " EMS vans in " << name
                   << " was tested and does not shorten the plan; the limit is elsewhere.";
            }
            a.actions.push_back(os.str());
        }
        if (fewestExits == 1) {
            a.actions.push_back("During an emergency run " + exits + " one-way outbound (100% capacity), with EMS "
                                "already inside " + name + " so nothing needs to drive in.");
            a.actions.push_back("Long term: add a second access road out of " + name + ".");
        }
        if (critical && done == latest && secondLatest >= 0 && latest - secondLatest >= 5) {
            os.str("");
            os << "Issue " << name << "'s evacuation order early: it finishes " << latest - secondLatest
               << " min after the next-slowest zone, so a head start of about that much takes it off the critical path.";
            a.actions.push_back(os.str());
        }
        if (a.meanCarWaitMin >= LONG_WAIT_MIN)
            a.actions.push_back("Phase departures from " + name + " (staggered orders by street) so cars don't queue at "
                                "the exits.");
        if (clearance > SLOW_CLEARANCE_MIN)
            a.actions.push_back("Long term: widen or add lanes on " + exits + ".");
        if (a.actions.empty()) a.actions.push_back("No action needed under this scenario.");
        out.push_back(a);
    }

    // Show the highest-risk zones first; among ties prioritize slower-clearing zones.
    auto rank = [](const std::string& r) { return r == "HIGH" ? 0 : r == "MEDIUM" ? 1 : 2; };
    std::stable_sort(out.begin(), out.end(), [&](const ZoneAdvice& x, const ZoneAdvice& y) {
        if (rank(x.risk) != rank(y.risk)) return rank(x.risk) < rank(y.risk);
        return std::max(x.carsDoneMin, x.emsDoneMin) > std::max(y.carsDoneMin, y.emsDoneMin);
    });
    return out;
}
