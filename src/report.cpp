// report.cpp - Formats the plan as the DEC 2026 evacuation routing report.
#include "report.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <map>
#include <sstream>
#include <tuple>

namespace {

const double CRITICAL_UTILIZATION = 0.90;  // peak hourly use at or above this is "critical"
const char* RULE = "==================================================";

std::string pct(double x) {
    std::ostringstream os;
    os << std::fixed << std::setprecision(1) << 100.0 * x << "%";
    return os.str();
}

std::string range(int lo, int hi) {
    return lo == hi ? std::to_string(lo) : std::to_string(lo) + "-" + std::to_string(hi);
}

// Route string such as "D-C-A" built from a convoy's legs.
std::string routeOf(const Scenario& sc, const Convoy& c) {
    std::string s = sc.nodes[c.origin];
    for (const Leg& leg : c.legs) s += "-" + sc.nodes[leg.to];
    return s;
}

// Per road-direction usage summary.
struct ChannelStats {
    std::string name;          // e.g. "C->A" (or "A-C" when capacity is shared)
    long long vehicles = 0;    // total vehicles that used it
    double peak = 0;           // highest utilization over any 60-minute window
    int peakStart = 0;         // minute that window starts
    int overloadedMinutes = 0; // minutes where more vehicles entered than allowed
};

std::vector<ChannelStats> channelStats(const ReportInput& in) {
    const Scenario& sc = in.sc;
    const Planner& p = in.planner;
    std::vector<ChannelStats> out(p.channelCount());
    for (int ch = 0; ch < p.channelCount(); ++ch) {
        int r = p.roadOfChannel(ch);
        const Road& road = sc.roads[r];
        ChannelStats& cs = out[ch];
        if (in.opt.sharedCapacity) cs.name = road.id;
        else if (ch % 2 == 0) cs.name = sc.nodes[road.a] + "->" + sc.nodes[road.b];
        else cs.name = sc.nodes[road.b] + "->" + sc.nodes[road.a];

        int len = p.usageLength(ch);
        if (len == 0) continue;
        // Prefix sums of vehicles entering and slot capacity, for 60-minute windows.
        int span = len + 60;
        std::vector<long long> usedSum(span + 1, 0), capSum(span + 1, 0);
        for (int t = 0; t < span; ++t) {
            int u = p.used(ch, t), c = p.slotCapacity(r, t);
            usedSum[t + 1] = usedSum[t] + u;
            capSum[t + 1] = capSum[t] + c;
            cs.vehicles += u;
            if (u > c) ++cs.overloadedMinutes;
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

    long long evacuated = 0, remaining = 0;
    std::vector<long long> zoneTotal(n, 0);
    for (const Convoy& c : plan.committed) { evacuated += c.people; zoneTotal[c.origin] += c.people; }
    for (const Convoy& c : plan.stranded) { remaining += c.people; zoneTotal[c.origin] += c.people; }

    std::vector<ChannelStats> stats = channelStats(in);
    int overloadedRoads = 0, closedViolations = 0;
    for (const ChannelStats& cs : stats) overloadedRoads += cs.overloadedMinutes > 0;
    for (const Convoy& c : plan.committed)
        for (const Leg& leg : c.legs)
            if (in.planner.factorAt(leg.road, leg.enter) <= 0) ++closedViolations;
    bool shelterOver = false;
    for (int i = 0; i < n; ++i) {
        long long capacity = sc.shelterCapacity[i] +
                             plan.shelterTentOwners[i] * in.opt.tentCapacity;
        shelterOver |= plan.shelterUsed[i] > capacity;
    }

    // ---------------- Header ----------------
    out << RULE << "\nDEC 2026 EVACUATION ROUTING REPORT\n" << RULE << "\n";
    out << "SCENARIO: " << sc.name << "\n";
    out << "PLANNING MODE: "
        << (in.opt.foresight ? "Foresight (all events known in advance)"
                             : "Reactive (events handled when they occur, unstarted trips re-planned)")
        << "\n";
    out << "VEHICLE OCCUPANCY: " << sc.occupancy << " people/vehicle\n";
    out << "STATUS: "
        << (remaining == 0 ? "Completed Successful" : "Partial - " + std::to_string(remaining) + " people could not be evacuated")
        << "\n";
    out << "ESTIMATED COMPLETION TIME: " << plan.completionMin << " minutes (last vehicle arrives at a shelter)\n";
    if (sc.idealTimeMin >= 0) {
        out << "IDEAL EVACUATION TIME: " << sc.idealTimeMin << " minutes ("
            << (plan.completionMin <= sc.idealTimeMin
                    ? "met"
                    : "exceeded by " + std::to_string(plan.completionMin - sc.idealTimeMin) + " minutes")
            << ")\n";
    }
    out << "THEORETICAL LOWER BOUND (t=0 network): " << std::fixed << std::setprecision(1)
        << in.before.lowerBoundMin << " minutes" << std::defaultfloat << std::setprecision(6) << "\n";
    out << "PEOPLE EVACUATED: " << evacuated << " / " << (evacuated + remaining) << "\n\n";

    // ---------------- Assignments ----------------
    out << "EVACUATION ASSIGNMENTS:\n";
    using Key = std::tuple<int, int, std::string>;  // origin, shelter, route
    struct Group { long long vehicles = 0, people = 0; int dep0 = 1 << 30, dep1 = -1, arr0 = 1 << 30, arr1 = -1; bool inPlace = false; };
    std::map<Key, Group> groups;
    for (const Convoy& c : plan.committed) {
        Group& g = groups[Key{c.origin, c.shelter, routeOf(sc, c)}];
        g.vehicles += c.vehicles;
        g.people += c.people;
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
            out << " (already at shelter: " << g.people << " people shelter in place)\n";
            continue;
        }
        out << " via Route " << route << " (" << g.vehicles << " vehicles, " << g.people << " people, depart min "
            << range(g.dep0, g.dep1) << ", arrive min " << range(g.arr0, g.arr1) << ")\n";
    }
    if (groups.empty()) out << "- None\n";
    out << "\n";

    // ---------------- Events ----------------
    if (in.hasEvents) {
        out << "EVENTS AND RE-PLANNING:\n";
        for (const EventLog& e : plan.events) {
            out << "- T=" << e.time << " min: " << e.text;
            if (!in.opt.foresight) out << " (re-planned unstarted trips of " << e.vehiclesReplanned << " vehicles)";
            out << "\n";
        }
        out << "\n";
    }

    // ---------------- Capacity analysis ----------------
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
    out << "- Road usage (vehicles, peak 60-minute utilization):\n";
    for (const ChannelStats& cs : stats) {
        if (cs.vehicles == 0) continue;
        out << "    " << std::left << std::setw(8) << cs.name << std::right << std::setw(6) << cs.vehicles
            << " veh   peak " << std::setw(6) << pct(cs.peak) << " (min " << cs.peakStart << "-"
            << cs.peakStart + 59 << ")\n";
    }
    for (int i = 0; i < n; ++i) {
        if (!sc.isShelter[i]) continue;
        long long capacity = sc.shelterCapacity[i] +
                             plan.shelterTentOwners[i] * in.opt.tentCapacity;
        out << "- Shelter " << sc.nodes[i] << " Utilization: " << plan.shelterUsed[i] << " / " << capacity;
        if (capacity > 0)
            out << " (" << pct(static_cast<double>(plan.shelterUsed[i]) / capacity) << ")";
        if (plan.shelterTentOwners[i] > 0)
            out << " including " << plan.shelterTentOwners[i] << " tent(s)";
        if (sc.shelterClosed[i]) out << " [closed]";
        out << "\n";
    }
    out << "- Shelter capacities respected: " << (shelterOver ? "NO" : "Yes") << "\n\n";

    // ---------------- Critical roads ----------------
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
    out << "- Bottleneck analysis uses listed shelter capacities; tent capacity is included in the evacuation plan only.\n";
    out << "\n";

    // ---------------- Remaining ----------------
    out << "REMAINING UNEVACUATED: " << remaining << " people\n";
    long long room = 0;
    for (int i = 0; i < n; ++i)
        if (sc.isShelter[i] && in.planner.shelterOpenAt(i, plan.completionMin))
            room += std::max(0LL, sc.shelterCapacity[i] +
                                      plan.shelterTentOwners[i] * in.opt.tentCapacity -
                                      plan.shelterUsed[i]);
    std::map<int, long long> left;
    for (const Convoy& c : plan.stranded) left[c.node] += c.people;
    for (const auto& [node, people] : left) {
        bool unreachable = std::find(in.after.unreachable.begin(), in.after.unreachable.end(), node) !=
                           in.after.unreachable.end();
        out << "- " << people << " people at " << sc.nodes[node] << ": "
            << (room == 0 ? "no shelter space remains"
                          : unreachable ? "no open road connects this node to an open shelter"
                                        : "no shelter with space is reachable in time")
            << "\n";
    }
    out << "\n";

    // ---------------- Assumptions ----------------
    out << "MODEL ASSUMPTIONS:\n";
    out << "- People are converted to vehicles at " << sc.occupancy << " people/vehicle (rounded up per zone).\n";
    out << "- Roads are two-way; "
        << (in.opt.sharedCapacity ? "both directions share one capacity.\n"
                                  : "each direction has the full listed capacity.\n");
    out << "- Capacity (veh/hr x condition factor) is spread evenly over each hour in 1-minute slots.\n";
    out << "- Travel time is the listed free-flow time"
        << (in.opt.bpr ? ", increased by the BPR curve t0*(1+0.15(v/c)^4) using the previous hour's load.\n"
                       : "; capacity limits are enforced by holding vehicles until road space is free.\n");
    out << "- Residents already at an open shelter node shelter in place, up to its capacity.\n";
    out << "- " << std::lround(in.opt.tentOwnerFraction * 100) << "% of evacuees own a "
        << in.opt.tentCapacity << "-person tent (owner included); each tent adds up to "
        << in.opt.tentCapacity << " places at the owner's shelter.\n";
    out << "- Tent owners are counted across the total evacuee population (rounded down), then apportioned by zone.\n";
    out << "- Vehicles already on a road when it closes may finish that road.\n";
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

}  // namespace

void writeJson(std::ostream& out, const ReportInput& in) {
    const Scenario& sc = in.sc;
    const PlanResult& plan = in.plan;
    const int n = static_cast<int>(sc.nodes.size());
    auto sep = [](size_t i) { return i ? "," : ""; };

    out << "{\n\"source\":\"cpp\",\"scenario\":" << jsonStr(sc.name) << ",\"occupancy\":" << sc.occupancy
        << ",\"options\":{\"foresight\":" << (in.opt.foresight ? "true" : "false")
        << ",\"bpr\":" << (in.opt.bpr ? "true" : "false")
        << ",\"sharedCapacity\":" << (in.opt.sharedCapacity ? "true" : "false")
        << ",\"tentOwnerFraction\":" << in.opt.tentOwnerFraction
        << ",\"tentCapacity\":" << in.opt.tentCapacity << "},\n";

    out << "\"nodes\":[";
    for (int i = 0; i < n; ++i) {
        int closed = in.planner.shelterClosedFrom(i);
        long long capacity = sc.shelterCapacity[i] +
                             plan.shelterTentOwners[i] * in.opt.tentCapacity;
        out << sep(i) << "{\"name\":" << jsonStr(sc.nodes[i]) << ",\"shelter\":" << (sc.isShelter[i] ? "true" : "false")
            << ",\"capacity\":" << capacity << ",\"baseCapacity\":" << sc.shelterCapacity[i]
            << ",\"tentOwners\":" << plan.shelterTentOwners[i] << ",\"population\":" << sc.population[i]
            << ",\"closedFrom\":" << (closed > 1000000 ? -1 : closed) << "}";
    }
    out << "],\n\"roads\":[";
    for (size_t r = 0; r < sc.roads.size(); ++r) {
        const Road& road = sc.roads[r];
        out << sep(r) << "{\"id\":" << jsonStr(road.id) << ",\"a\":" << road.a << ",\"b\":" << road.b
            << ",\"capacityVehHr\":" << road.capacityVehHr << ",\"travelMin\":" << road.travelMin << ",\"schedule\":[";
        const auto& s = in.planner.schedule(static_cast<int>(r));
        for (size_t k = 0; k < s.size(); ++k) out << sep(k) << "[" << s[k].first << "," << s[k].second << "]";
        out << "]}";
    }
    out << "],\n\"events\":[";
    for (size_t i = 0; i < plan.events.size(); ++i)
        out << sep(i) << "{\"time\":" << plan.events[i].time << ",\"text\":" << jsonStr(plan.events[i].text)
            << ",\"vehiclesReplanned\":" << plan.events[i].vehiclesReplanned << "}";
    out << "],\n\"convoys\":[";
    for (size_t i = 0; i < plan.committed.size(); ++i) {
        const Convoy& c = plan.committed[i];
        out << sep(i) << "\n{\"origin\":" << c.origin << ",\"start\":" << c.start << ",\"shelter\":" << c.shelter
            << ",\"vehicles\":" << c.vehicles << ",\"people\":" << c.people
            << ",\"tentOwners\":" << c.tentOwners << ",\"arrival\":" << c.arrival
            << ",\"legs\":[";
        for (size_t k = 0; k < c.legs.size(); ++k) {
            const Leg& l = c.legs[k];
            out << sep(k) << "[" << l.road << "," << l.from << "," << l.to << "," << l.enter << "," << l.exit << "]";
        }
        out << "]}";
    }
    out << "],\n\"stranded\":[";
    for (size_t i = 0; i < plan.stranded.size(); ++i)
        out << sep(i) << "{\"node\":" << plan.stranded[i].node << ",\"origin\":" << plan.stranded[i].origin
            << ",\"people\":" << plan.stranded[i].people << "}";
    out << "],\n\"shelterUsed\":[";
    for (int i = 0; i < n; ++i) out << sep(i) << plan.shelterUsed[i];
    out << "],\n\"shelterTentOwners\":[";
    for (int i = 0; i < n; ++i) out << sep(i) << plan.shelterTentOwners[i];
    out << "],\n\"completionMin\":" << plan.completionMin << ",\"lowerBoundMin\":" << in.before.lowerBoundMin
        << ",\"maxFlowVehHr\":" << in.before.maxFlowVehHr << ",\"cutRoads\":[";
    for (size_t i = 0; i < in.before.cutRoads.size(); ++i) out << sep(i) << in.before.cutRoads[i];
    out << "]\n}\n";
}
