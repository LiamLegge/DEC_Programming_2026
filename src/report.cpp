// report.cpp - Formats the plan as the DEC 2026 evacuation routing report.
#include "report.h"

#include "risk.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <map>
#include <sstream>
#include <tuple>

namespace {

const double CRITICAL_UTILIZATION = 0.90;  // peak hourly use at or above this is "critical"
const char* RULE = "==================================================";

// Render a fraction as a percentage with one decimal place.
std::string pct(double x) {
    std::ostringstream os;
    os << std::fixed << std::setprecision(1) << 100.0 * x << "%";
    return os.str();
}

std::string range(int lo, int hi) {
    return lo == hi ? std::to_string(lo) : std::to_string(lo) + "-" + std::to_string(hi);
}

// Route string such as "D-C-A": the start node, then each leg's end node.
std::string routeOf(const Scenario& sc, int start, const std::vector<Leg>& legs) {
    std::string s = sc.nodes[start];
    for (const Leg& leg : legs) s += "-" + sc.nodes[leg.to];
    return s;
}

// A shelter's places: its listed beds plus the tents pitched there.
long long shelterPlaces(const Scenario& sc, const PlanResult& plan, int i) {
    return sc.shelterCapacity[i] + plan.shelterTents[i] * sc.tentCapacity;
}

std::string vanName(const Scenario& sc, const EmsVehicle& v) {
    return sc.nodes[v.home] + "-" + std::to_string(v.number);
}

// Per road-direction usage summary. Capacity in each minute is the
// direction's effective limit: the full slot when the road ran one way, half
// when it ran both ways.
struct ChannelStats {
    std::string name;          // e.g. "C->A"
    long long vehicles = 0;    // total vehicles that used it
    double peak = 0;           // highest utilization over any 60-minute window
    int peakStart = 0;         // minute that window starts
    int overloadedMinutes = 0; // minutes where more vehicles entered than allowed
    int twoWayMinutes = 0;     // minutes this direction shared the road with the other
};

std::vector<ChannelStats> channelStats(const ReportInput& in) {
    const Scenario& sc = in.sc;
    const Planner& p = in.planner;
    std::vector<ChannelStats> out(p.channelCount());
    for (int ch = 0; ch < p.channelCount(); ++ch) {
        int r = Planner::roadOfChannel(ch), other = ch ^ 1;
        const Road& road = sc.roads[r];
        ChannelStats& cs = out[ch];
        cs.name = ch % 2 == 0 ? sc.nodes[road.a] + "->" + sc.nodes[road.b] : sc.nodes[road.b] + "->" + sc.nodes[road.a];

        // Include 60 trailing minutes so the final departures are represented
        // in a complete rolling window, even when no later vehicles depart.
        int len = p.usageLength(ch);
        if (len == 0) continue;
        // Prefix sums of vehicles entering and effective capacity, for 60-minute windows.
        int span = len + 60;
        std::vector<long long> usedSum(span + 1, 0), capSum(span + 1, 0);
        for (int t = 0; t < span; ++t) {
            int u = p.used(ch, t), c = p.effectiveCapacity(ch, t);
            usedSum[t + 1] = usedSum[t] + u;
            capSum[t + 1] = capSum[t] + c;
            cs.vehicles += u;
            if (u > c || u + p.used(other, t) > p.slotCapacity(r, t)) ++cs.overloadedMinutes;
            if (u > 0 && p.used(other, t) > 0) ++cs.twoWayMinutes;
        }
        for (int k = 0; k + 60 <= span; ++k) {
            long long u = usedSum[k + 60] - usedSum[k], c = capSum[k + 60] - capSum[k];
            if (u == 0) continue;
            double ratio = c > 0 ? static_cast<double>(u) / c : 99.0;
            if (ratio > cs.peak) { cs.peak = ratio; cs.peakStart = k; }
        }
    }
    return out;
}

}  // namespace

void writeReport(std::ostream& out, const ReportInput& in) {
    const Scenario& sc = in.sc;
    const PlanResult& plan = in.plan;
    const int n = static_cast<int>(sc.nodes.size());

    // Reconcile people across car, EMS, in-place, and unresolved outcomes.
    // zoneTotal includes original residents and any population added by events.
    long long byCar = 0, inPlace = 0, byEms = 0, carsLeft = 0, emsLeft = 0, aboard = 0;
    std::vector<long long> zoneTotal(n, 0), emsPicked(n, 0), emsWaiting(n, 0);
    for (const Convoy& c : plan.committed) {
        (c.legs.empty() ? inPlace : byCar) += c.people;
        zoneTotal[c.origin] += c.people;
    }
    for (const Convoy& c : plan.stranded) { carsLeft += c.people; zoneTotal[c.origin] += c.people; }
    for (const EmsTrip& t : plan.emsTrips) {
        (t.shelter >= 0 ? byEms : aboard) += t.people;
        zoneTotal[t.zone] += t.people;
        emsPicked[t.zone] += t.people;
    }
    for (const EmsRequest& r : plan.emsLeft) { emsLeft += r.people; zoneTotal[r.node] += r.people; emsWaiting[r.node] += r.people; }
    const long long evacuated = byCar + inPlace + byEms;
    const long long remaining = carsLeft + emsLeft + aboard;
    long long emsNeeded = byEms + aboard + emsLeft;

    // Precompute consistency checks shown later in the capacity section.
    std::vector<ChannelStats> stats = channelStats(in);
    int overloadedRoads = 0, closedViolations = 0;
    for (const ChannelStats& cs : stats) overloadedRoads += cs.overloadedMinutes > 0;
    auto countClosed = [&](const std::vector<Leg>& legs) {
        for (const Leg& leg : legs)
            if (in.planner.factorAt(leg.road, leg.enter) <= 0) ++closedViolations;
    };
    for (const Convoy& c : plan.committed) countClosed(c.legs);
    for (const EmsTrip& t : plan.emsTrips) { countClosed(t.inbound); countClosed(t.outbound); }
    bool shelterOver = false;
    for (int i = 0; i < n; ++i) shelterOver |= plan.shelterUsed[i] > shelterPlaces(sc, plan, i);

    // ---------------- Header ----------------
    // Summarize the scenario, key assumptions, outcome, and lower-bound
    // comparison before listing individual assignments.
    out << RULE << "\nDEC 2026 EVACUATION ROUTING REPORT\n" << RULE << "\n";
    out << "SCENARIO: " << sc.name << "\n";
    out << "PLANNING MODE: "
        << (in.opt.foresight ? "Foresight (all events known in advance)"
                             : "Reactive (events handled when they occur, unstarted trips re-planned)")
        << "\n";
    if (in.opt.risk && in.opt.risk->active())
        out << "RISK-AWARE: weights route " << in.opt.risk->routeWeight << ", shelter " << in.opt.risk->shelterWeight
            << ", EMS " << in.opt.risk->emsWeight << " (learned from " << in.opt.risk->learnedRuns
            << " simulated disasters, tested on held-out ones)\n";
    out << "CAR OCCUPANCY: " << sc.occupancy << " people/car (riders coordinate through the alert app)";
    if (sc.fileOccupancy > 0 && std::fabs(sc.fileOccupancy - sc.occupancy) > 1e-9)
        out << "; file listed " << sc.fileOccupancy;
    out << "\n";
    out << "CAR ACCESS: " << std::lround(sc.carAccess * 100) << "% drive themselves; " << emsNeeded
        << " people wait for EMS\n";
    out << "TENTS: " << plan.totalTents << " of " << plan.totalCars << " cars carry a " << sc.tentCapacity
        << "-person tent (" << std::lround(sc.tentCarShare * 100) << "%), adding up to " << plan.totalTents * sc.tentCapacity
        << " shelter places\n";
    int stationed = 0;
    for (int v : sc.emsStationed) stationed += v;
    out << "EMS FLEET: " << plan.emsVehicles.size() << " vans (" << sc.emsPerShelter << " per open shelter";
    if (stationed > 0) out << ", " << stationed << " stationed in zones";
    out << "), " << sc.emsCapacity << " seats each, " << sc.emsLoadMin << " min to load\n";
    if (plan.shortfall) {
        out << "SHELTER SHORTFALL: at min " << plan.shortfallMin << ", " << plan.shortfallDemand
            << " people still needed a place but only " << plan.shortfallBeds << " beds were free (plus up to "
            << plan.shortfallTentPlaces << " tent places, if every tent car got in).\n"
            << "  Places are shared fairly: every zone gets places for about " << std::lround(plan.shortfallShare * 100)
            << "% of its people, split the same way between car evacuees and EMS pickups:\n  ";
        for (size_t k = 0; k < plan.shortfallZones.size(); ++k) {
            const ZoneShare& z = plan.shortfallZones[k];
            out << (k ? ", " : "") << sc.nodes[z.node] << " " << z.places << " of " << z.people;
        }
        out << ". Places nobody can use are passed on.\n";
    }
    out << "STATUS: "
        << (remaining == 0 ? "Completed Successful" : "Partial - " + std::to_string(remaining) + " people could not be evacuated")
        << "\n";
    out << "ESTIMATED COMPLETION TIME: " << plan.completionMin << " minutes (cars done at min "
        << plan.carCompletionMin << ", EMS done at min " << plan.emsCompletionMin << ")\n";
    if (sc.idealTimeMin >= 0) {
        out << "IDEAL EVACUATION TIME: " << sc.idealTimeMin << " minutes ("
            << (plan.completionMin <= sc.idealTimeMin
                    ? "met"
                    : "exceeded by " + std::to_string(plan.completionMin - sc.idealTimeMin) + " minutes")
            << ")\n";
    }
    out << "THEORETICAL LOWER BOUND (t=0 network): " << std::fixed << std::setprecision(1)
        << in.before.lowerBoundMin << " minutes (car flow " << in.before.flowBoundMin << ", longest car trip "
        << in.before.travelBoundMin << ", longest EMS run " << in.before.emsBoundMin << ", EMS fleet "
        << in.before.emsFleetBoundMin << ")" << std::defaultfloat
        << std::setprecision(6) << "\n";
    out << "PEOPLE EVACUATED: " << evacuated << " / " << (evacuated + remaining) << " (" << byCar << " by car, "
        << byEms << " by EMS, " << inPlace << " sheltered in place)\n\n";

    // ---------------- Car assignments ----------------
    // Combine convoys with the same origin, shelter, and route into compact
    // departure/arrival ranges for the human-readable report.
    out << "CAR EVACUATION ASSIGNMENTS:\n";
    using Key = std::tuple<int, int, std::string>;  // origin, shelter, route
    struct Group { long long vehicles = 0, people = 0, tents = 0; int dep0 = 1 << 30, dep1 = -1, arr0 = 1 << 30, arr1 = -1; bool inPlace = false; };
    std::map<Key, Group> groups;
    for (const Convoy& c : plan.committed) {
        Group& g = groups[Key{c.origin, c.shelter, routeOf(sc, c.origin, c.legs)}];
        g.vehicles += c.vehicles;
        g.people += c.people;
        g.tents += c.tents;
        g.inPlace = c.legs.empty();
        int dep = c.legs.empty() ? c.arrival : c.legs.front().enter;
        g.dep0 = std::min(g.dep0, dep);
        g.dep1 = std::max(g.dep1, dep);
        g.arr0 = std::min(g.arr0, c.arrival);
        g.arr1 = std::max(g.arr1, c.arrival);
    }
    for (const auto& [key, g] : groups) {
        const auto& [origin, shelter, route] = key;
        out << "- Node " << sc.nodes[origin] << " (" << zoneTotal[origin] << " pop) -> Shelter " << sc.nodes[shelter];
        if (g.inPlace) {
            out << " (already at shelter: " << g.people << " people shelter in place";
            if (g.tents > 0) out << ", " << g.tents << " tents";
            out << ")\n";
            continue;
        }
        out << " via Route " << route << " (" << g.vehicles << " cars, " << g.people << " people, ";
        if (g.tents > 0) out << g.tents << " tents, ";
        out << "depart min "
            << range(g.dep0, g.dep1) << ", arrive min " << range(g.arr0, g.arr1) << ")\n";
    }
    if (groups.empty()) out << "- None\n";
    out << "\n";

    // ---------------- EMS ----------------
    // Show pickup success by zone, then each van's ordered runs and any
    // passengers who remain aboard because a shelter could not be reached.
    out << "EMS PICKUPS:\n";
    for (int i = 0; i < n; ++i) {
        if (emsPicked[i] + emsWaiting[i] == 0) continue;
        out << "- Node " << sc.nodes[i] << ": " << emsPicked[i] << " of " << emsPicked[i] + emsWaiting[i]
            << " people picked up\n";
    }
    for (size_t v = 0; v < plan.emsVehicles.size(); ++v) {
        std::vector<const EmsTrip*> runs;
        long long carried = 0;
        for (const EmsTrip& t : plan.emsTrips)
            if (t.vehicle == static_cast<int>(v)) { runs.push_back(&t); carried += t.people; }
        out << "- Van " << vanName(sc, plan.emsVehicles[v]) << ": " << runs.size() << " run(s), " << carried << " people\n";
        for (const EmsTrip* t : runs) {
            int from = t->inbound.empty() ? t->zone : t->inbound.front().from;
            out << "    min " << t->start << ": " << (t->inbound.empty() ? "at " + sc.nodes[t->zone] : routeOf(sc, from, t->inbound))
                << " empty, load " << t->people << " at " << sc.nodes[t->zone] << " (min " << t->pickupStart << "-"
                << t->pickupDone << "), ";
            if (t->shelter >= 0)
                out << routeOf(sc, t->zone, t->outbound) << " to Shelter " << sc.nodes[t->shelter] << ", arrive min "
                    << t->arrival << "\n";
            else
                out << "STRANDED aboard at " << sc.nodes[t->node] << " (no shelter with room reachable)\n";
        }
    }
    if (plan.emsVehicles.empty()) out << "- No EMS vans (no open shelters or EMS_VEHICLES_PER_SHELTER is 0)\n";
    out << "\n";

    // ---------------- Events ----------------
    if (in.hasEvents) {
        out << "EVENTS AND RE-PLANNING:\n";
        for (const EventLog& e : plan.events) {
            out << "- T=" << e.time << " min: " << e.text;
            if (!in.opt.foresight)
                out << " (re-planned unstarted trips of " << e.vehiclesReplanned << " cars and " << e.emsTripsReplanned
                    << " EMS runs)";
            out << "\n";
        }
        out << "\n";
    }

    // ---------------- Capacity analysis ----------------
    // Report per-direction road usage and shelter bed/tent occupancy, alongside
    // checks against the exact reservations maintained by the planner.
    out << "CAPACITY ANALYSIS:\n";
    const ChannelStats* peak = nullptr;
    for (const ChannelStats& cs : stats)
        if (cs.vehicles > 0 && (!peak || cs.peak > peak->peak)) peak = &cs;
    if (overloadedRoads == 0) {
        out << "- All road capacities respected";
        if (peak) out << " (Peak utilization: Road " << peak->name << " at " << pct(peak->peak) << ")";
        out << "\n";
    } else {
        out << "- WARNING: " << overloadedRoads << " road direction(s) exceeded capacity\n";
    }
    out << "- Closed roads used: " << (closedViolations == 0 ? "None" : std::to_string(closedViolations) + " leg(s)") << "\n";
    out << "- Road usage (vehicles incl. EMS, peak 60-minute utilization, minutes run two-way):\n";
    for (const ChannelStats& cs : stats) {
        if (cs.vehicles == 0) continue;
        out << "    " << std::left << std::setw(8) << cs.name << std::right << std::setw(6) << cs.vehicles
            << " veh   peak " << std::setw(6) << pct(cs.peak) << " (min " << cs.peakStart << "-"
            << cs.peakStart + 59 << ")   two-way " << cs.twoWayMinutes << " min\n";
    }
    for (int i = 0; i < n; ++i) {
        if (!sc.isShelter[i]) continue;
        long long places = shelterPlaces(sc, plan, i);
        out << "- Shelter " << sc.nodes[i] << " Utilization: " << plan.shelterUsed[i] << " / " << places;
        if (places > 0) out << " (" << pct(static_cast<double>(plan.shelterUsed[i]) / places) << ")";
        if (plan.shelterTents[i] > 0)
            out << " = " << sc.shelterCapacity[i] << " beds + " << plan.shelterTents[i] << " tents x " << sc.tentCapacity;
        if (sc.shelterClosed[i]) out << " [closed]";
        out << "\n";
    }
    out << "- Shelter capacities respected: " << (shelterOver ? "NO" : "Yes") << "\n\n";

    // ---------------- Critical roads ----------------
    // Distinguish actual capacity violations from roads that are merely near
    // saturation, then include the network min-cut as a structural bottleneck.
    out << "CRITICAL / OVERLOADED ROADS:\n";
    bool any = false;
    for (const ChannelStats& cs : stats) {
        if (cs.overloadedMinutes > 0) {
            out << "- OVERLOADED: Road " << cs.name << " (" << cs.overloadedMinutes << " minutes over capacity)\n";
            any = true;
        } else if (cs.peak >= CRITICAL_UTILIZATION) {
            out << "- Critical: Road " << cs.name << " at " << pct(cs.peak) << " of capacity\n";
            any = true;
        }
    }
    if (!any) out << "- None\n";
    auto cutList = [&](const FlowAnalysis& fa) {
        std::string s;
        for (int r : fa.cutRoads) s += (s.empty() ? "" : ", ") + sc.roads[r].id;
        return s.empty() ? std::string("none (no flow possible)") : s;
    };
    out << "- Network bottleneck at t=0 (min cut): " << cutList(in.before) << " -> max "
        << std::lround(in.before.maxFlowVehHr) << " veh/hr into shelters\n";
    if (in.hasEvents)
        out << "- Network bottleneck after all events: " << cutList(in.after) << " -> max "
            << std::lround(in.after.maxFlowVehHr) << " veh/hr into shelters\n";
    out << "\n";

    // ---------------- Remaining ----------------
    // Explain unresolved groups using the final shelter room and reachability
    // analysis, rather than reporting only a total count.
    out << "REMAINING UNEVACUATED: " << remaining << " people\n";
    long long room = 0;
    for (int i = 0; i < n; ++i)
        if (sc.isShelter[i] && in.planner.shelterOpenAt(i, plan.completionMin))
            room += std::max(0LL, shelterPlaces(sc, plan, i) - plan.shelterUsed[i]);
    auto reason = [&](int node) {
        bool unreachable = std::find(in.after.unreachable.begin(), in.after.unreachable.end(), node) !=
                           in.after.unreachable.end();
        return room == 0 ? "no shelter space remains"
               : unreachable ? "no open road connects this node to an open shelter"
                             : "no shelter with space is reachable in time";
    };
    std::map<int, long long> leftCars;
    for (const Convoy& c : plan.stranded) leftCars[c.node] += c.people;
    for (const auto& [node, people] : leftCars)
        out << "- " << people << " car evacuees at " << sc.nodes[node] << ": " << reason(node) << "\n";
    for (int i = 0; i < n; ++i)
        if (emsWaiting[i] > 0)
            out << "- " << emsWaiting[i] << " people waiting for EMS at " << sc.nodes[i] << ": "
                << (plan.emsVehicles.empty() ? "no EMS vans available" : reason(i)) << "\n";
    for (const EmsTrip& t : plan.emsTrips)
        if (t.shelter < 0)
            out << "- " << t.people << " people aboard van " << vanName(sc, plan.emsVehicles[t.vehicle]) << " at "
                << sc.nodes[t.node] << ": no shelter with room is reachable\n";
    out << "\n";

    // ---------------- Preventative measures ----------------
    // The advisor's zone ranking and actions are included alongside any
    // network-wide shortfall that cannot be solved by rerouting.
    out << "PREVENTATIVE MEASURES (vulnerable zones and actions to take before the next emergency):\n";
    if (plan.shortfall) {
        long long beds = 0, people = 0;
        for (int i = 0; i < n; ++i) {
            people += zoneTotal[i];
            if (sc.isShelter[i] && !sc.shelterClosed[i]) beds += sc.shelterCapacity[i];
        }
        out << "- Network: shelters are oversubscribed (" << people << " people evacuating, " << beds
            << " beds plus up to " << plan.totalTents * sc.tentCapacity << " tent places). Open more shelter capacity\n"
               "  (schools, arenas, out-of-area shelters) before the season; no routing change can fix this.\n";
    }
    for (const ZoneAdvice& a : in.advice) {
        const std::string& name = sc.nodes[a.node];
        out << "- Zone " << name << " [" << a.risk << "]: " << a.people << " people (" << a.cars << " cars, " << a.emsPeople
            << " need EMS); " << a.exits << " independent exit route(s)";
        if (a.exitsAfter != a.exits) out << " (" << a.exitsAfter << " after events)";
        out << "; ";
        if (a.carsDoneMin >= 0) out << "last car safe at min " << a.carsDoneMin;
        if (a.carsDoneMin >= 0 && a.emsDoneMin >= 0) out << ", ";
        if (a.emsDoneMin >= 0) out << "last EMS drop-off at min " << a.emsDoneMin;
        if (a.carsDoneMin < 0 && a.emsDoneMin < 0) out << "nobody reached safety";
        out << "\n";
        if (!a.reasons.empty()) {
            out << "    Why: ";
            for (size_t k = 0; k < a.reasons.size(); ++k) out << (k ? "; " : "") << a.reasons[k];
            out << "\n";
        }
        for (const std::string& act : a.actions) out << "    -> " << act << "\n";
    }
    if (in.advice.empty()) out << "- No zones to assess\n";
    out << "\n";

    // ---------------- Assumptions ----------------
    // Keep the model's simplifications visible so report consumers can
    // interpret the plan and its estimates appropriately.
    out << "MODEL ASSUMPTIONS:\n";
    out << "- Everyone is alerted at t=0 by phone and reports their situation in the app; riders and drivers\n"
           "  with spare seats are matched, so every car leaves full at " << sc.occupancy << " people.\n";
    out << "- " << std::lround(sc.carAccess * 100) << "% of residents leave by car; the rest (rounded up per zone) have\n"
           "  no ride and wait for EMS.\n";
    out << "- " << std::lround(sc.tentCarShare * 100) << "% of cars (rounded down overall, split across zones) carry a "
        << sc.tentCapacity << "-person tent, pitched at the\n  shelter the car reaches; it adds " << sc.tentCapacity
        << " places there. EMS passengers bring no tents.\n";
    out << "- EMS vans (" << sc.emsPerShelter << " per shelter open at the start, " << sc.emsCapacity
        << " seats) take " << sc.emsLoadMin << " min to load and are planned before cars, so they get road capacity first.\n";
    out << "- Each EMS dispatch sends the van free soonest to the waiting group it can reach first.\n";
    out << "- All roads are two-way. In any minute a road used in one direction gives it 100% of capacity;\n"
           "  used in both directions, each direction gets 50%.\n";
    out << "- Capacity (veh/hr x condition factor) is spread evenly over each hour in 1-minute slots.\n";
    out << "- Travel time is the listed free-flow time"
        << (in.opt.bpr ? ", increased by the BPR curve t0*(1+0.15(v/c)^4) using the previous hour's load.\n"
                       : "; capacity limits are enforced by holding vehicles until road space is free.\n");
    out << "- Residents already at an open shelter node shelter in place, up to its capacity.\n";
    out << "- Shelters can be filled to 100% of their beds plus tent places; tent space at a shelter is unlimited.\n";
    out << "- Vehicles already on a road when it closes may finish that road; loaded EMS vans are re-routed.\n";
    out << "- A closing shelter keeps the people already inside and those on their final road.\n";
    out << "\n";

    if (!sc.warnings.empty()) {
        out << "INPUT NOTES:\n";
        for (const std::string& w : sc.warnings) out << "- " << w << "\n";
        out << "\n";
    }
    out << RULE << "\n";
}

namespace {

// Escape a string for JSON, including quotes, backslashes, and control bytes.
std::string jsonStr(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
        else out += c;
    }
    return out + "\"";
}

void jsonLegs(std::ostream& out, const std::vector<Leg>& legs) {
    // Each leg is serialized as [road, from, to, enterMinute, exitMinute].
    out << "[";
    for (size_t k = 0; k < legs.size(); ++k) {
        const Leg& l = legs[k];
        out << (k ? "," : "") << "[" << l.road << "," << l.from << "," << l.to << "," << l.enter << "," << l.exit << "]";
    }
    out << "]";
}

}  // namespace

void writeJson(std::ostream& out, const ReportInput& in) {
    const Scenario& sc = in.sc;
    const PlanResult& plan = in.plan;
    const int n = static_cast<int>(sc.nodes.size());
    auto sep = [](size_t i) { return i ? "," : ""; };

    // The viewer consumes compact, indexed entities; all node references in
    // this JSON match the Scenario's node indices.
    out << "{\n\"source\":\"cpp\",\"scenario\":" << jsonStr(sc.name) << ",\"occupancy\":" << sc.occupancy
        << ",\"carAccess\":" << sc.carAccess << ",\"ems\":{\"perShelter\":" << sc.emsPerShelter
        << ",\"capacity\":" << sc.emsCapacity << ",\"loadMin\":" << sc.emsLoadMin << "}"
        << ",\"tents\":{\"carShare\":" << sc.tentCarShare << ",\"capacity\":" << sc.tentCapacity
        << ",\"total\":" << plan.totalTents << ",\"cars\":" << plan.totalCars << "}"
        << ",\"options\":{\"foresight\":" << (in.opt.foresight ? "true" : "false")
        << ",\"bpr\":" << (in.opt.bpr ? "true" : "false") << "},\n";

    // Network geometry and changing road conditions support map rendering.
    out << "\"nodes\":[";
    for (int i = 0; i < n; ++i) {
        int closed = in.planner.shelterClosedFrom(i);
        out << sep(i) << "{\"name\":" << jsonStr(sc.nodes[i]) << ",\"shelter\":" << (sc.isShelter[i] ? "true" : "false")
            << ",\"capacity\":" << sc.shelterCapacity[i] << ",\"tents\":" << plan.shelterTents[i]
            << ",\"population\":" << sc.population[i] << ",\"closedFrom\":" << (closed > 1000000 ? -1 : closed);
        if (!std::isnan(sc.longitude[i]) && !std::isnan(sc.latitude[i]))
            out << ",\"lon\":" << sc.longitude[i] << ",\"lat\":" << sc.latitude[i];
        out << "}";
    }
    out << "],\n\"roads\":[";
    for (size_t r = 0; r < sc.roads.size(); ++r) {
        const Road& road = sc.roads[r];
        out << sep(r) << "{\"id\":" << jsonStr(road.id) << ",\"a\":" << road.a << ",\"b\":" << road.b
            << ",\"capacityVehHr\":" << road.capacityVehHr << ",\"travelMin\":" << road.travelMin << ",\"distanceKm\":" << road.distanceKm << ",\"oneWay\":" << (road.oneWay ? "true" : "false") << ",\"schedule\":[";
        const auto& s = in.planner.schedule(static_cast<int>(r));
        for (size_t k = 0; k < s.size(); ++k) out << sep(k) << "[" << s[k].first << "," << s[k].second << "]";
        out << "]}";
    }
    // Plan outcomes include assignments, incomplete evacuations, and EMS state
    // so the viewer can animate both vehicles and people still waiting.
    out << "],\n\"events\":[";
    for (size_t i = 0; i < plan.events.size(); ++i)
        out << sep(i) << "{\"time\":" << plan.events[i].time << ",\"text\":" << jsonStr(plan.events[i].text)
            << ",\"vehiclesReplanned\":" << plan.events[i].vehiclesReplanned
            << ",\"emsTripsReplanned\":" << plan.events[i].emsTripsReplanned << "}";
    out << "],\n\"convoys\":[";
    for (size_t i = 0; i < plan.committed.size(); ++i) {
        const Convoy& c = plan.committed[i];
        out << sep(i) << "\n{\"origin\":" << c.origin << ",\"start\":" << c.start << ",\"shelter\":" << c.shelter
            << ",\"vehicles\":" << c.vehicles << ",\"people\":" << c.people << ",\"tents\":" << c.tents
            << ",\"arrival\":" << c.arrival << ",\"legs\":";
        jsonLegs(out, c.legs);
        out << "}";
    }
    out << "],\n\"stranded\":[";
    for (size_t i = 0; i < plan.stranded.size(); ++i)
        out << sep(i) << "{\"node\":" << plan.stranded[i].node << ",\"origin\":" << plan.stranded[i].origin
            << ",\"people\":" << plan.stranded[i].people << "}";
    out << "],\n\"emsVehicles\":[";
    for (size_t i = 0; i < plan.emsVehicles.size(); ++i)
        out << sep(i) << "{\"home\":" << plan.emsVehicles[i].home << ",\"number\":" << plan.emsVehicles[i].number << "}";
    out << "],\n\"emsTrips\":[";
    for (size_t i = 0; i < plan.emsTrips.size(); ++i) {
        const EmsTrip& t = plan.emsTrips[i];
        out << sep(i) << "\n{\"vehicle\":" << t.vehicle << ",\"zone\":" << t.zone << ",\"people\":" << t.people
            << ",\"start\":" << t.start << ",\"pickupStart\":" << t.pickupStart << ",\"pickupDone\":" << t.pickupDone
            << ",\"shelter\":" << t.shelter << ",\"arrival\":" << t.arrival << ",\"node\":" << t.node << ",\"inbound\":";
        jsonLegs(out, t.inbound);
        out << ",\"outbound\":";
        jsonLegs(out, t.outbound);
        out << "}";
    }
    out << "],\n\"emsLeft\":[";
    for (size_t i = 0; i < plan.emsLeft.size(); ++i)
        out << sep(i) << "{\"node\":" << plan.emsLeft[i].node << ",\"ready\":" << plan.emsLeft[i].ready
            << ",\"people\":" << plan.emsLeft[i].people << "}";
    // Advice retains explanatory text as well as measured values for tooltips.
    out << "],\n\"advice\":[";
    for (size_t i = 0; i < in.advice.size(); ++i) {
        const ZoneAdvice& a = in.advice[i];
        out << sep(i) << "\n{\"node\":" << a.node << ",\"risk\":" << jsonStr(a.risk) << ",\"people\":" << a.people
            << ",\"cars\":" << a.cars << ",\"emsPeople\":" << a.emsPeople << ",\"stranded\":" << a.stranded
            << ",\"exits\":" << a.exits << ",\"exitsAfter\":" << a.exitsAfter << ",\"carsDoneMin\":" << a.carsDoneMin
            << ",\"emsDoneMin\":" << a.emsDoneMin << ",\"twoWayMinutes\":" << a.twoWayMinutes
            << ",\"stationVans\":" << a.stationVans << ",\"whatIfCompletionMin\":" << a.whatIfCompletionMin
            << ",\"whatIfEmsDoneMin\":" << a.whatIfEmsDoneMin << ",\"whatIfTwoWayMinutes\":" << a.whatIfTwoWayMinutes
            << ",\"reasons\":[";
        for (size_t k = 0; k < a.reasons.size(); ++k) out << sep(k) << jsonStr(a.reasons[k]);
        out << "],\"actions\":[";
        for (size_t k = 0; k < a.actions.size(); ++k) out << sep(k) << jsonStr(a.actions[k]);
        out << "]}";
    }
    out << "],\n\"shelterUsed\":[";
    for (int i = 0; i < n; ++i) out << sep(i) << plan.shelterUsed[i];
    out << "],\n\"completionMin\":" << plan.completionMin << ",\"carCompletionMin\":" << plan.carCompletionMin
        << ",\"emsCompletionMin\":" << plan.emsCompletionMin << ",\"shortfall\":";
    if (plan.shortfall)
        out << "{\"min\":" << plan.shortfallMin << ",\"demand\":" << plan.shortfallDemand << ",\"beds\":" << plan.shortfallBeds
            << ",\"tentPlaces\":" << plan.shortfallTentPlaces << ",\"share\":" << plan.shortfallShare << "}";
    else
        out << "null";
    out << ",\"lowerBoundMin\":" << in.before.lowerBoundMin
        << ",\"maxFlowVehHr\":" << in.before.maxFlowVehHr << ",\"cutRoads\":[";
    for (size_t i = 0; i < in.before.cutRoads.size(); ++i) out << sep(i) << in.before.cutRoads[i];
    out << "]\n}\n";
}
