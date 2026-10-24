// risk.cpp - Learn disaster risk, tune the weights, evaluate. See risk.h.
#include "risk.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <map>
#include <sstream>

#include "advisor.h"
#include "simulate.h"

namespace {

const char* RULE = "==================================================";

// Formatting helpers keep numeric output consistent across all sections of the
// learned-risk report.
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

std::string pctStr(double share) { return std::to_string(std::lround(share * 100)) + "%"; }

std::string titleCase(const std::string& s) {
    std::string t = s;
    if (!t.empty()) t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
    return t;
}

// Everyone not delivered to a shelter: stranded car groups, EMS pickups never
// made, and passengers on vans that could not reach a shelter.
long long strandedOf(const PlanResult& r) {
    long long s = 0;
    for (const Convoy& c : r.stranded) s += c.people;
    for (const EmsRequest& q : r.emsLeft) s += q.people;
    for (const EmsTrip& t : r.emsTrips)
        if (t.shelter < 0) s += t.people;
    return s;
}

struct Outcome {
    // Aggregate result for one disaster type over a batch of independent runs.
    std::vector<int> completions;
    long long stranded = 0;
    int strandedRuns = 0;
};

double meanOf(const std::vector<int>& v) {
    if (v.empty()) return 0;
    double s = 0;
    for (int x : v) s += x;
    return s / v.size();
}

int p90(std::vector<int> v) {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(std::ceil(0.9 * v.size())) - 1];
}

// Plans `runs` disasters of every type (seeds from `seed`) with these options.
// A fresh copy of the base scenario prevents event changes leaking between runs.
std::vector<Outcome> evaluate(const Scenario& base, const PlannerOptions& opt, const RiskOptions& ro, uint32_t seed,
                              int runs) {
    std::vector<Outcome> out(ro.types.size());
    for (size_t ti = 0; ti < ro.types.size(); ++ti) {
        for (int run = 0; run < runs; ++run) {
            Scenario sc = base;
            std::string desc;
            sc.events = generateDisaster(base, ro.types[ti], runSeed(seed, static_cast<int>(ti), run), ro.horizonMin, desc);
            Planner p(sc, opt);
            PlanResult res = p.run();
            long long s = strandedOf(res);
            out[ti].completions.push_back(res.completionMin);
            out[ti].stranded += s;
            out[ti].strandedRuns += s > 0;
        }
    }
    return out;
}

// Tuning objective: mean people stranded + 0.1 x mean finish minutes,
// averaged over disaster types (saving one person is worth 10 minutes).
double objective(const std::vector<Outcome>& out, int runs) {
    if (out.empty()) return 0;
    double j = 0;
    for (const Outcome& o : out) j += static_cast<double>(o.stranded) / runs + 0.1 * meanOf(o.completions);
    return j / out.size();
}

std::string weightsStr(const RiskModel& m) {
    std::ostringstream os;
    os << "route " << m.routeWeight << ", shelter " << m.shelterWeight << ", EMS " << m.emsWeight;
    return os.str();
}

}  // namespace

RiskModel trainRiskAware(const Scenario& input, const PlannerOptions& plainIn, const RiskOptions& ro, std::ostream& out) {
    Scenario base = input;
    base.events.clear();
    PlannerOptions plain = plainIn;
    plain.risk = nullptr;
    const int n = static_cast<int>(base.nodes.size());
    const int m = static_cast<int>(base.roads.size());
    const int T = static_cast<int>(ro.types.size());
    const uint32_t learnSeed = ro.seed + 101, tuneSeed = ro.seed + 202;

    // Risk learning and validation use generated disasters, so discard the
    // scenario's own event list for these three experiment phases.
    // ---- 1. Learn: closure / loss probabilities and zone vulnerability ----
    RiskModel model;
    model.roadClose.assign(m, 0);
    model.shelterLoss.assign(n, 0);
    model.zoneVuln.assign(n, 0);
    model.learnedRuns = T * ro.learnRuns;
    for (int ti = 0; ti < T; ++ti) {
        struct Z { int runs = 0, high = 0, stranded = 0, few = 0; };
        std::map<int, Z> zones;
        for (int run = 0; run < ro.learnRuns; ++run) {
            Scenario sc = base;
            std::string desc;
            sc.events = generateDisaster(base, ro.types[ti], runSeed(learnSeed, ti, run), ro.horizonMin, desc);
            Planner p(sc, plain);
            PlanResult res = p.run();
            for (const ZoneAdvice& a : adviseZones(sc, plain, p, res, false)) {
                Z& z = zones[a.node];
                ++z.runs;
                z.high += a.risk == "HIGH";
                z.stranded += a.stranded > 0;
                z.few += std::min(a.exits, a.exitsAfter) <= 1;
            }
            for (const Event& ev : sc.events) {
                if (ev.type == EventType::RoadCondition && ev.value <= 0) model.roadClose[base.roadIndex(ev.target)] += 1;
                else if (ev.type == EventType::ShelterClosure) model.shelterLoss[base.nodeIndex.at(ev.target)] += 1;
            }
        }
        for (const auto& [node, z] : zones) {
            double s = (0.5 * z.stranded + 0.3 * z.few + 0.2 * z.high) / z.runs;
            model.zoneVuln[node] = std::max(model.zoneVuln[node], s);
        }
    }
    for (double& v : model.roadClose) v /= std::max(1, model.learnedRuns);
    for (double& v : model.shelterLoss) v /= std::max(1, model.learnedRuns);

    // ---- 2. Tune the weights on separate training seeds ----
    // Coordinate search changes one preference weight at a time. It is small
    // and deterministic, and avoids a combinatorial search over all triples.
    std::vector<std::string> tuneLog;
    auto score = [&](const RiskModel& cand) {
        PlannerOptions o = plain;
        o.risk = cand.active() ? &cand : nullptr;
        return objective(evaluate(base, o, ro, tuneSeed, ro.tuneRuns), ro.tuneRuns);
    };
    RiskModel best = model;
    double bestJ = score(best), plainJ = bestJ;
    tuneLog.push_back("plain planner (all weights 0): J = " + fixed2(bestJ));
    const char* names[3] = {"EMS", "route", "shelter"};
    for (int k = 0; k < 3; ++k) {
        for (double g : ro.grid) {
            RiskModel cand = best;
            double& w = k == 0 ? cand.emsWeight : k == 1 ? cand.routeWeight : cand.shelterWeight;
            if (std::fabs(w - g) < 1e-12) continue;
            w = g;
            double j = score(cand);
            std::ostringstream os;
            os << names[k] << " weight " << g << " (" << weightsStr(cand) << "): J = " << fixed2(j);
            if (j < bestJ - 0.005) {  // near-ties keep the simpler (earlier, smaller) weights
                best = cand;
                bestJ = j;
                os << "  <- best so far";
            }
            tuneLog.push_back(os.str());
        }
    }

    // ---- 3. Held-out test, and the plain scenario as given ----
    // Compare both planners on identical seeds so the effect of weights is
    // isolated from random variation.
    PlannerOptions riskOpt = plain;
    riskOpt.risk = best.active() ? &best : nullptr;
    std::vector<Outcome> testPlain = evaluate(base, plain, ro, ro.seed, ro.testRuns);
    std::vector<Outcome> testRisk = best.active() ? evaluate(base, riskOpt, ro, ro.seed, ro.testRuns) : testPlain;
    double jPlain = objective(testPlain, ro.testRuns), jRisk = objective(testRisk, ro.testRuns);
    Planner p0(input, plain), p1(input, riskOpt);
    PlanResult r0 = p0.run(), r1 = p1.run();

    // ---- Report ----
    // Include learned signals, tuning history, held-out results, and the
    // trade-off on the actual scenario so users can audit the recommendation.
    out << RULE << "\nDEC 2026 RISK-AWARE PLANNING REPORT\n" << RULE << "\n";
    out << "SCENARIO: " << base.name << "\n";
    out << "LEARN: " << ro.learnRuns << " runs per type (seed " << learnSeed << ") to estimate road, shelter and zone risk\n";
    out << "TUNE: " << ro.tuneRuns << " runs per type (seed " << tuneSeed << ") to choose the weights\n";
    out << "TEST: " << ro.testRuns << " held-out runs per type (seed " << ro.seed
        << ", the same disasters as --simulate), never used for learning or tuning\n";
    out << "DISASTER TYPES: ";
    for (int ti = 0; ti < T; ++ti) out << (ti ? ", " : "") << ro.types[ti];
    out << "\n\n";

    out << "LEARNED RISK (learning runs):\n";
    std::vector<std::pair<double, int>> roads, shelters, zones;
    for (int r = 0; r < m; ++r) if (model.roadClose[r] > 0) roads.push_back({model.roadClose[r], r});
    for (int i = 0; i < n; ++i) if (model.shelterLoss[i] > 0) shelters.push_back({model.shelterLoss[i], i});
    for (int i = 0; i < n; ++i) if (model.zoneVuln[i] > 0) zones.push_back({model.zoneVuln[i], i});
    auto byShare = [](const auto& x, const auto& y) { return x.first > y.first; };
    std::stable_sort(roads.begin(), roads.end(), byShare);
    std::stable_sort(shelters.begin(), shelters.end(), byShare);
    std::stable_sort(zones.begin(), zones.end(), byShare);
    out << "- Roads most likely to close: ";
    for (size_t k = 0; k < roads.size() && k < 6; ++k) out << (k ? ", " : "") << base.roads[roads[k].second].id << " " << pctStr(roads[k].first);
    out << (roads.empty() ? "none\n" : "\n");
    out << "- Shelters most likely to be lost: ";
    for (size_t k = 0; k < shelters.size(); ++k) out << (k ? ", " : "") << base.nodes[shelters[k].second] << " " << pctStr(shelters[k].first);
    out << (shelters.empty() ? "none\n" : "\n");
    out << "- Most vulnerable zones: ";
    for (size_t k = 0; k < zones.size(); ++k) out << (k ? ", " : "") << base.nodes[zones[k].second] << " " << fixed2(zones[k].first);
    out << (zones.empty() ? "none\n" : "\n");
    out << "\n";

    out << "HOW THE RISK IS USED (capacity limits are unchanged; only route, shelter and pickup choices change):\n";
    out << "- Route choice: each road adds route weight x its closure probability (min) to a route's cost.\n";
    out << "- Shelter choice: a destination adds shelter weight x its loss probability (min).\n";
    out << "- EMS priority: a waiting group counts as EMS weight x its zone vulnerability (min) closer.\n\n";

    out << "WEIGHT TUNING (objective J = mean stranded people + 0.1 x mean finish min, tuning runs):\n";
    for (const std::string& line : tuneLog) out << "- " << line << "\n";
    out << "- Chosen: " << weightsStr(best) << " (J " << fixed2(plainJ) << " -> " << fixed2(bestJ) << ")\n\n";

    out << "HELD-OUT TEST (plain planner vs risk-aware):\n";
    double sPlain = 0, sRisk = 0, cPlain = 0, cRisk = 0;
    for (int ti = 0; ti < T; ++ti) {
        const Outcome &a = testPlain[ti], &b = testRisk[ti];
        out << "- " << titleCase(ro.types[ti]) << ": finish mean " << fixed1(meanOf(a.completions)) << " -> "
            << fixed1(meanOf(b.completions)) << " min (90%: " << p90(a.completions) << " -> " << p90(b.completions)
            << "); stranded mean " << fixed1(static_cast<double>(a.stranded) / ro.testRuns) << " -> "
            << fixed1(static_cast<double>(b.stranded) / ro.testRuns) << " people; runs with anyone stranded "
            << pctStr(static_cast<double>(a.strandedRuns) / ro.testRuns) << " -> "
            << pctStr(static_cast<double>(b.strandedRuns) / ro.testRuns) << "\n";
        sPlain += static_cast<double>(a.stranded) / ro.testRuns;
        sRisk += static_cast<double>(b.stranded) / ro.testRuns;
        cPlain += meanOf(a.completions);
        cRisk += meanOf(b.completions);
    }
    out << "- All types: J " << fixed2(jPlain) << " -> " << fixed2(jRisk) << "; stranded mean " << fixed1(sPlain / T)
        << " -> " << fixed1(sRisk / T) << " people; finish mean " << fixed1(cPlain / T) << " -> " << fixed1(cRisk / T) << " min\n\n";

    long long st0 = strandedOf(r0), st1 = strandedOf(r1);
    out << "PLAIN SCENARIO (as given, with its own events): finish " << r0.completionMin << " -> " << r1.completionMin
        << " min, stranded " << st0 << " -> " << st1 << " people";
    if (r1.completionMin > r0.completionMin) out << " (cost of caution: +" << r1.completionMin - r0.completionMin << " min)";
    out << "\n\n";

    out << "VERDICT: ";
    if (!best.active())
        out << "tuning found no weights that beat the plain planner on the training disasters; keep the plain planner.\n";
    else if (jRisk < jPlain - 1e-9)
        out << "risk-aware planning is better on disasters it never saw (J " << fixed2(jPlain) << " -> " << fixed2(jRisk)
            << "); use it with weights " << weightsStr(best) << ".\n";
    else
        out << "the tuned weights helped on the training disasters but not on the held-out ones (J " << fixed2(jPlain)
            << " -> " << fixed2(jRisk) << "); keep the plain planner.\n";
    out << RULE << "\n";

    // Never activate a model that only improved its tuning sample.
    if (!(jRisk < jPlain - 1e-9)) best.routeWeight = best.shelterWeight = best.emsWeight = 0;
    return best;
}
