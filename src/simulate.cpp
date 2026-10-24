// simulate.cpp - Disaster scenario simulator. See simulate.h.
#include "simulate.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iomanip>
#include <map>
#include <queue>
#include <sstream>

#include "advisor.h"

uint32_t Rng::next() {
    // Mulberry32 step; unsigned 32-bit overflow is part of the algorithm.
    a_ += 0x6D2B79F5u;
    uint32_t t = a_;
    t = (t ^ (t >> 15)) * (t | 1u);
    t ^= t + (t ^ (t >> 7)) * (t | 61u);
    return t ^ (t >> 14);
}

uint32_t runSeed(uint32_t seed, int type, int run) {
    // Mix the base seed with type and run indices so each pair has its own
    // repeatable stream without relying on iteration order elsewhere.
    uint32_t h = seed;
    h = (h ^ static_cast<uint32_t>(type + 1)) * 0x85EBCA6Bu;
    h = (h ^ static_cast<uint32_t>(run + 1)) * 0xC2B2AE35u;
    return h ^ (h >> 16);
}

namespace {

const char* RULE = "==================================================";

// Free-flow travel time from src to every node over all roads; -1 if unreachable.
// This defines the simulator's network distance even when coordinates are absent.
std::vector<int> travelFrom(const Scenario& sc, int src) {
    const int n = static_cast<int>(sc.nodes.size());
    std::vector<int> dist(n, -1);
    using Item = std::pair<int, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    dist[src] = 0;
    pq.push({0, src});
    while (!pq.empty()) {
        auto [t, u] = pq.top();
        pq.pop();
        if (t > dist[u]) continue;
        for (const Road& r : sc.roads) {
            if (r.a != u && r.b != u) continue;
            int v = r.a == u ? r.b : r.a;
            if (dist[v] < 0 || t + r.travelMin < dist[v]) {
                dist[v] = t + r.travelMin;
                pq.push({dist[v], v});
            }
        }
    }
    return dist;
}

std::string pctStr(double share) { return std::to_string(std::lround(share * 100)) + "%"; }

std::string fixed1(double x) {
    std::ostringstream os;
    os << std::fixed << std::setprecision(1) << x;
    return os.str();
}

std::string fixed2(double x) {
    std::ostringstream os;
    os << std::fixed << std::setprecision(2) << x;
    return os.str();
}

std::string titleCase(const std::string& s) {
    std::string t = s;
    if (!t.empty()) t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
    return t;
}

// 90th percentile (nearest rank); -1 if empty.
int p90(std::vector<int> v) {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    size_t k = static_cast<size_t>(std::ceil(0.9 * v.size())) - 1;
    return v[k];
}

double mean(const std::vector<int>& v) {
    if (v.empty()) return 0;
    double s = 0;
    for (int x : v) s += x;
    return s / v.size();
}

struct ZoneAgg {
    // Per-zone run counts and outcomes for one disaster type.
    int runs = 0, high = 0, strandedRuns = 0, fewExitRuns = 0;
    long long strandedPeople = 0, emsPeople = 0;
    std::vector<int> finishes;
};

struct TypeAgg {
    // Per-disaster-type totals, plus enough detail to report worst runs and
    // count which individual roads/shelters failed.
    std::map<int, ZoneAgg> zones;
    std::vector<int> completions;
    long long strandedPeople = 0, roadsClosed = 0, sheltersLost = 0;
    int strandedRuns = 0;
    std::vector<int> roadClosedRuns, shelterLostRuns;
    int worstRun = -1;
    long long worstStranded = -1;
    int worstCompletion = -1;
    std::string worstDescription;
    uint32_t worstSeed = 0;
};

// Mean completion and stranded people over the same seeds as the main runs,
// with `vans` extra EMS vans based in `zone`.
std::pair<double, double> stationedWhatIf(const Scenario& base, const PlannerOptions& opt, const SimOptions& so,
                                          int typeIdx, int zone, int vans) {
    // Reuse exactly the same generated seeds as the baseline to make this a
    // paired comparison of the extra-vans recommendation.
    double completion = 0, stranded = 0;
    for (int run = 0; run < so.runs; ++run) {
        Scenario sc = base;
        sc.emsStationed[zone] += vans;
        std::string desc;
        sc.events = generateDisaster(base, so.types[typeIdx], runSeed(so.seed, typeIdx, run), so.horizonMin, desc);
        Planner p(sc, opt);
        PlanResult res = p.run();
        completion += res.completionMin;
        for (const ZoneAdvice& a : adviseZones(sc, opt, p, res, false)) stranded += a.stranded;
    }
    return {completion / so.runs, stranded / so.runs};
}

}  // namespace

std::vector<Event> generateDisaster(const Scenario& base, const std::string& type, uint32_t seed, int horizonMin,
                                   std::string& description) {
    const int n = static_cast<int>(base.nodes.size());
    const int m = static_cast<int>(base.roads.size());
    Rng rng(seed);
    const int epi = std::min(n - 1, static_cast<int>(rng.uniform() * n));
    std::vector<int> dist = travelFrom(base, epi);
    int maxD = 1;
    for (int d : dist) maxD = std::max(maxD, d);
    // Normalize shortest-path travel times to [0,1]. Unreachable nodes are
    // placed at the far edge of the synthetic disaster front.
    auto norm = [&](int i) { return dist[i] < 0 ? 1.0 : static_cast<double>(dist[i]) / maxD; };
    auto at = [](double t) { return static_cast<int>(std::floor(std::max(0.0, t))); };

    struct Hit { int time; double factor; const char* label; };
    std::vector<std::vector<Hit>> hits(m);
    std::vector<int> shelterClose(n, -1);
    const double H = horizonMin;
    std::ostringstream os;

    // Each template samples parameters once, then turns each road/shelter's
    // exposure into timed condition-change events.
    if (type == "wildfire") {
        // A front grows from the epicentre until it is contained; smoke runs ahead of it.
        double r0 = rng.uniform(0.0, 0.1), speed = rng.uniform(0.001, 0.004), smoke = rng.uniform(0.04, 0.08);
        double contained = rng.uniform(0.08, 0.25);
        // The evacuation order goes out when the fire is spotted, before the front arrives.
        double lead = rng.uniform(20, 60);
        for (int r = 0; r < m; ++r) {
            double d = (norm(base.roads[r].a) + norm(base.roads[r].b)) / 2;
            double tSmoke = lead + (d - r0 - smoke) / speed, tFire = lead + (d - r0) / speed;
            if (d <= contained + smoke && tSmoke <= H) hits[r].push_back({at(tSmoke), 0.25, "Hazardous (smoke)"});
            if (d <= contained && tFire <= H) hits[r].push_back({at(tFire), 0.0, "Closed (fire)"});
        }
        for (int i = 0; i < n; ++i) {
            double tFire = lead + (norm(i) - r0) / speed;
            if (base.isShelter[i] && norm(i) <= contained && tFire <= H) shelterClose[i] = at(tFire);
        }
        os << "fire spotted near " << base.nodes[epi] << " " << std::lround(lead) << " min before it spreads, at " << std::lround(speed * 1000) / 10.0
           << "% of the network per min and is contained at " << std::lround(contained * 100) << "%";
    } else if (type == "flood") {
        // Water rises around a low point: roads are Reduced, then patchily Closed.
        double radius = rng.uniform(0.2, 0.55), onset = rng.uniform(10, 40), peak = onset + rng.uniform(20, 60);
        for (int r = 0; r < m; ++r) {
            double u1 = rng.uniform(), u2 = rng.uniform(), u3 = rng.uniform();
            double d = (norm(base.roads[r].a) + norm(base.roads[r].b)) / 2;
            if (d >= radius) continue;
            double p = 1.0 - d / radius;
            if (u1 < p) hits[r].push_back({at(onset), 0.5, "Reduced (flooding)"});
            if (u2 < 0.8 * p && peak + (d / radius) * 30 * u3 <= H)
                hits[r].push_back({at(peak + (d / radius) * 30 * u3), 0.0, "Closed (flooded)"});
        }
        for (int i = 0; i < n; ++i) {
            double u = rng.uniform(), inner = 0.6 * radius;
            if (base.isShelter[i] && norm(i) < inner && u < 1.0 - norm(i) / inner) shelterClose[i] = at(peak);
        }
        os << "flood around " << base.nodes[epi] << ", reaching " << std::lround(radius * 100)
           << "% of the network, rising from min " << std::lround(onset) << " and peaking at min " << std::lround(peak);
    } else {
        // Hurricane: rain bands everywhere, worst near landfall, debris closes roads.
        double eye = rng.uniform(0.3, 0.6), landfall = rng.uniform(20, 60);
        for (int r = 0; r < m; ++r) {
            double u1 = rng.uniform(), u2 = rng.uniform(), u3 = rng.uniform(), u4 = rng.uniform();
            double d = (norm(base.roads[r].a) + norm(base.roads[r].b)) / 2;
            if (u1 < 0.6) hits[r].push_back({at(u2 * landfall), 0.5, "Reduced (rain bands)"});
            if (d < eye) hits[r].push_back({at(landfall), 0.25, "Hazardous (winds)"});
            if (u3 < 0.10 + 0.25 * (1.0 - d)) hits[r].push_back({at(landfall + u4 * 90), 0.0, "Closed (debris)"});
        }
        for (int i = 0; i < n; ++i) {
            double u1 = rng.uniform(), u2 = rng.uniform();
            if (base.isShelter[i] && u1 < 0.35 * (1.0 - norm(i))) shelterClose[i] = at(landfall + u2 * 60);
        }
        os << "landfall near " << base.nodes[epi] << " at min " << std::lround(landfall) << ", strongest winds within "
           << std::lround(eye * 100) << "% of the network";
    }
    description = os.str();

    // A road only ever gets worse in these templates. Sort its candidate hits
    // and emit an event only when capacity falls below its current condition.
    std::vector<Event> events;
    for (int r = 0; r < m; ++r) {
        std::sort(hits[r].begin(), hits[r].end(), [](const Hit& x, const Hit& y) {
            return x.time != y.time ? x.time < y.time : x.factor < y.factor;
        });
        double current = base.roads[r].initialFactor;
        for (const Hit& h : hits[r]) {
            if (h.factor >= current - 1e-9) continue;
            Event ev;
            ev.time = h.time;
            ev.type = EventType::RoadCondition;
            ev.target = base.roads[r].id;
            ev.value = h.factor;
            ev.label = h.label;
            events.push_back(ev);
            current = h.factor;
        }
    }
    for (int i = 0; i < n; ++i) {
        if (shelterClose[i] < 0 || base.shelterClosed[i]) continue;
        Event ev;
        ev.time = shelterClose[i];
        ev.type = EventType::ShelterClosure;
        ev.target = base.nodes[i];
        ev.label = "Closed";
        events.push_back(ev);
    }
    std::stable_sort(events.begin(), events.end(), [](const Event& x, const Event& y) { return x.time < y.time; });
    return events;
}

void simulateDisasters(const Scenario& input, const PlannerOptions& opt, const SimOptions& so, std::ostream& out) {
    Scenario base = input;
    base.events.clear();  // each run brings its own disaster
    const int n = static_cast<int>(base.nodes.size());
    const int m = static_cast<int>(base.roads.size());
    const int T = static_cast<int>(so.types.size());

    // The scenario's hand-authored events are replaced by a fresh generated
    // disaster on every run; aggregate plan and zone outcomes by type.
    std::vector<TypeAgg> agg(T);
    for (int ti = 0; ti < T; ++ti) {
        TypeAgg& ta = agg[ti];
        ta.roadClosedRuns.assign(m, 0);
        ta.shelterLostRuns.assign(n, 0);
        for (int run = 0; run < so.runs; ++run) {
            Scenario sc = base;
            std::string desc;
            uint32_t seed = runSeed(so.seed, ti, run);
            sc.events = generateDisaster(base, so.types[ti], seed, so.horizonMin, desc);
            Planner p(sc, opt);
            PlanResult res = p.run();
            std::vector<ZoneAdvice> advice = adviseZones(sc, opt, p, res, false);

            long long stranded = 0;
            for (const ZoneAdvice& a : advice) {
                ZoneAgg& z = ta.zones[a.node];
                ++z.runs;
                z.high += a.risk == "HIGH";
                if (a.stranded > 0) { ++z.strandedRuns; z.strandedPeople += a.stranded; }
                if (std::min(a.exits, a.exitsAfter) <= 1) ++z.fewExitRuns;
                int finish = std::max(a.carsDoneMin, a.emsDoneMin);
                if (finish >= 0) z.finishes.push_back(finish);
                z.emsPeople += a.emsPeople;
                stranded += a.stranded;
            }
            for (const Event& ev : sc.events) {
                if (ev.type == EventType::RoadCondition && ev.value <= 0) {
                    ++ta.roadClosedRuns[base.roadIndex(ev.target)];
                    ++ta.roadsClosed;
                } else if (ev.type == EventType::ShelterClosure) {
                    ++ta.shelterLostRuns[base.nodeIndex.at(ev.target)];
                    ++ta.sheltersLost;
                }
            }
            ta.completions.push_back(res.completionMin);
            ta.strandedPeople += stranded;
            ta.strandedRuns += stranded > 0;
            if (stranded > ta.worstStranded || (stranded == ta.worstStranded && res.completionMin > ta.worstCompletion)) {
                ta.worstRun = run;
                ta.worstStranded = stranded;
                ta.worstCompletion = res.completionMin;
                ta.worstDescription = desc;
                ta.worstSeed = seed;
            }
        }
    }

    // ---- Zone vulnerability score: the worst disaster type for each zone ----
    // Use the worst type rather than averaging unlike hazards, then rank zones
    // so the action plan starts with the most exposed communities.
    struct ZoneRank { int node; double score; int worstType; };
    std::vector<ZoneRank> ranking;
    std::vector<int> zoneIds;
    for (const TypeAgg& ta : agg)
        for (const auto& [node, z] : ta.zones)
            if (std::find(zoneIds.begin(), zoneIds.end(), node) == zoneIds.end()) zoneIds.push_back(node);
    std::sort(zoneIds.begin(), zoneIds.end());
    auto share = [](int k, int runs) { return runs > 0 ? static_cast<double>(k) / runs : 0.0; };
    for (int node : zoneIds) {
        ZoneRank zr{node, 0, 0};
        for (int ti = 0; ti < T; ++ti) {
            auto it = agg[ti].zones.find(node);
            if (it == agg[ti].zones.end()) continue;
            const ZoneAgg& z = it->second;
            double s = 0.5 * share(z.strandedRuns, z.runs) + 0.3 * share(z.fewExitRuns, z.runs) + 0.2 * share(z.high, z.runs);
            if (s > zr.score + 1e-12) { zr.score = s; zr.worstType = ti; }
        }
        ranking.push_back(zr);
    }
    std::stable_sort(ranking.begin(), ranking.end(), [](const ZoneRank& x, const ZoneRank& y) { return x.score > y.score; });

    // ---- Report ----
    // Summaries below use the same denominators (runs per type) so reported
    // percentages and means can be compared directly.
    out << RULE << "\nDEC 2026 DISASTER SIMULATION REPORT\n" << RULE << "\n";
    out << "SCENARIO: " << base.name << " (base network; its own events are replaced by simulated disasters)\n";
    out << "RUNS: " << so.runs << " per disaster type, seed " << so.seed << ", disasters act up to min " << so.horizonMin
        << ", " << (opt.foresight ? "foresight" : "reactive") << " planning\n";
    out << "DISASTER TYPES:\n";
    for (const std::string& t : so.types) {
        if (t == "wildfire")
            out << "- Wildfire: starts at a random location and spreads along the road network; smoke makes roads Hazardous\n"
                   "  ahead of the front, and the fire closes the roads and shelters it reaches.\n";
        else if (t == "flood")
            out << "- Flood: water rises around a random low point; roads inside are Reduced, then patchily Closed, and\n"
                   "  shelters near the centre may close.\n";
        else
            out << "- Hurricane: rain bands reduce roads everywhere, landfall makes nearby roads Hazardous, debris closes\n"
                   "  random roads (more near landfall), and some shelters lose power.\n";
    }
    out << "\n";

    out << "SUMMARY BY DISASTER TYPE:\n";
    for (int ti = 0; ti < T; ++ti) {
        const TypeAgg& ta = agg[ti];
        out << "- " << titleCase(so.types[ti]) << ": finish mean " << fixed1(mean(ta.completions)) << " min, 90% of runs by min "
            << p90(ta.completions) << "; people stranded in " << pctStr(share(ta.strandedRuns, so.runs)) << " of runs (mean "
            << fixed1(static_cast<double>(ta.strandedPeople) / so.runs) << " people); " << fixed1(static_cast<double>(ta.roadsClosed) / so.runs)
            << " roads closed and " << fixed1(static_cast<double>(ta.sheltersLost) / so.runs) << " shelters lost per run\n";
    }
    out << "\n";

    out << "ZONE VULNERABILITY (share of runs: rated HIGH / anyone stranded / cut to one exit or none; 90% finish min):\n";
    for (const ZoneRank& zr : ranking) {
        out << "- Zone " << base.nodes[zr.node] << " (score " << fixed2(zr.score) << ")\n";
        for (int ti = 0; ti < T; ++ti) {
            auto it = agg[ti].zones.find(zr.node);
            if (it == agg[ti].zones.end()) continue;
            const ZoneAgg& z = it->second;
            int fin = p90(z.finishes);
            out << "    " << std::left << std::setw(10) << titleCase(so.types[ti]) << std::right << " HIGH "
                << std::setw(4) << pctStr(share(z.high, z.runs)) << "  stranded " << std::setw(4)
                << pctStr(share(z.strandedRuns, z.runs)) << "  few exits " << std::setw(4) << pctStr(share(z.fewExitRuns, z.runs))
                << "  finish " << (fin >= 0 ? std::to_string(fin) : std::string("-")) << "\n";
        }
    }
    out << "\n";

    out << "SHELTERS AT RISK:\n";
    bool anyShelter = false;
    for (int i = 0; i < n; ++i) {
        if (!base.isShelter[i]) continue;
        std::string parts;
        bool risky = false;
        for (int ti = 0; ti < T; ++ti) {
            double s = share(agg[ti].shelterLostRuns[i], so.runs);
            if (s > 0) parts += (parts.empty() ? "" : ", ") + so.types[ti] + " " + pctStr(s);
            risky |= s >= 0.2;
        }
        if (parts.empty()) continue;
        anyShelter = true;
        out << "- Shelter " << base.nodes[i] << " lost in " << parts << " of runs";
        if (risky) {
            // Without this shelter, do the remaining beds still fit everyone?
            long long people = 0, beds = 0;
            for (int k = 0; k < n; ++k) {
                people += base.population[k];
                if (k != i && base.isShelter[k] && !base.shelterClosed[k]) beds += base.shelterCapacity[k];
            }
            out << " -> line up backup capacity (school, arena) away from it before the season";
            if (beds < people)
                out << ": without it the other shelters have " << beds << " beds for " << people
                    << " people (tents add some), so at least " << people - beds << " backup places are needed";
        }
        out << "\n";
    }
    if (!anyShelter) out << "- No shelter was lost in any run\n";
    out << "\n";

    out << "ROADS MOST OFTEN CLOSED:\n";
    std::vector<std::pair<int, int>> roadTotals;  // (closures across all types, road)
    for (int r = 0; r < m; ++r) {
        int total = 0;
        for (const TypeAgg& ta : agg) total += ta.roadClosedRuns[r];
        if (total > 0) roadTotals.push_back({total, r});
    }
    std::stable_sort(roadTotals.begin(), roadTotals.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    for (size_t k = 0; k < roadTotals.size() && k < 5; ++k) {
        int r = roadTotals[k].second;
        out << "- " << base.roads[r].id << ": closed in " << pctStr(share(roadTotals[k].first, so.runs * T)) << " of all runs (";
        for (int ti = 0; ti < T; ++ti) out << (ti ? ", " : "") << so.types[ti] << " " << pctStr(share(agg[ti].roadClosedRuns[r], so.runs));
        out << ")\n";
    }
    if (roadTotals.empty()) out << "- No road was closed in any run\n";
    else out << "  -> These roads are lost most often: harden, raise or clear them first.\n";
    out << "\n";

    // ---- Action plan ----
    out << "PRE-DISASTER ACTION PLAN (most vulnerable zones first):\n";
    int rankNo = 0, tested = 0;
    for (const ZoneRank& zr : ranking) {
        const std::string& name = base.nodes[zr.node];
        ++rankNo;
        out << rankNo << ". Zone " << name << " (score " << fixed2(zr.score) << ", worst under "
            << so.types[zr.worstType] << ")\n";
        std::string strandedTypes, fewTypes;
        bool needsEms = false;
        for (int ti = 0; ti < T; ++ti) {
            auto it = agg[ti].zones.find(zr.node);
            if (it == agg[ti].zones.end()) continue;
            const ZoneAgg& z = it->second;
            if (share(z.strandedRuns, z.runs) >= 0.2) strandedTypes += (strandedTypes.empty() ? "" : "/") + so.types[ti];
            if (share(z.fewExitRuns, z.runs) >= 0.3) fewTypes += (fewTypes.empty() ? "" : "/") + so.types[ti];
            needsEms |= z.emsPeople > 0;
        }
        bool acted = false;
        if (!strandedTypes.empty()) {
            out << "   -> Early evacuation: order " << name << " out as soon as a " << strandedTypes
                << " watch is issued; pre-position EMS, water and supplies there in case it is cut off.\n";
            acted = true;
        }
        if (!fewTypes.empty()) {
            out << "   -> Pre-plan one-way outbound operation of " << name << "'s exit roads and base EMS inside " << name
                << " during " << fewTypes << " season.\n";
            acted = true;
        }
        if (needsEms && tested < so.whatIfZones && zr.score > 0) {
            ++tested;
            int vans = std::max(1, base.emsPerShelter);
            std::string parts;
            bool helps = false;
            for (int ti = 0; ti < T; ++ti) {
                auto [comp, str] = stationedWhatIf(base, opt, so, ti, zr.node, vans);
                double baseComp = mean(agg[ti].completions);
                double baseStr = static_cast<double>(agg[ti].strandedPeople) / so.runs;
                helps |= comp < baseComp - 0.5 || str < baseStr - 0.5;
                parts += std::string(parts.empty() ? "" : "; ") + so.types[ti] + " finish " + fixed1(baseComp) + " -> " +
                         fixed1(comp) + " min, stranded " + fixed1(baseStr) + " -> " + fixed1(str);
            }
            out << "   -> Tested: " << vans << " EMS vans stationed in " << name << ": " << parts << ".";
            out << (helps ? " Recommended.\n" : " Little benefit; the limit is elsewhere.\n");
            acted = true;
        }
        if (!strandedTypes.empty() || !fewTypes.empty()) {
            out << "   -> Long term: a second, hardened access road out of " << name << ".\n";
            acted = true;
        }
        if (!acted) out << "   -> Monitor: the plan coped with every simulated disaster here.\n";
    }
    if (ranking.empty()) out << "- No zones to assess\n";
    out << "\n";

    out << "WORST RUN PER DISASTER TYPE (seed shown; replay it in the viewer):\n";
    for (int ti = 0; ti < T; ++ti) {
        const TypeAgg& ta = agg[ti];
        if (ta.worstRun < 0) continue;
        out << "- " << titleCase(so.types[ti]) << " run " << ta.worstRun + 1 << " (seed " << ta.worstSeed << "): "
            << ta.worstDescription << "; " << ta.worstStranded << " people stranded, finish min " << ta.worstCompletion << "\n";
    }
    out << RULE << "\n";
}
