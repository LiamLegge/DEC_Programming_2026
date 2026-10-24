// maxflow.cpp - Dinic max-flow / min-cut over the road network.
#include "maxflow.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <queue>

namespace {

struct Dinic {
    struct Arc { int to; double cap; int road; };
    std::vector<Arc> arcs;
    std::vector<std::vector<int>> g;
    std::vector<int> level, it;

    explicit Dinic(int n) : g(n), level(n), it(n) {}

    void addArc(int u, int v, double cap, int road) {
        g[u].push_back(static_cast<int>(arcs.size()));
        arcs.push_back({v, cap, road});
        g[v].push_back(static_cast<int>(arcs.size()));
        arcs.push_back({u, 0, road});
    }

    bool bfs(int s, int t) {
        std::fill(level.begin(), level.end(), -1);
        std::queue<int> q;
        level[s] = 0;
        q.push(s);
        while (!q.empty()) {
            int u = q.front();
            q.pop();
            for (int id : g[u])
                if (arcs[id].cap > 1e-9 && level[arcs[id].to] < 0) {
                    level[arcs[id].to] = level[u] + 1;
                    q.push(arcs[id].to);
                }
        }
        return level[t] >= 0;
    }

    double dfs(int u, int t, double f) {
        if (u == t) return f;
        for (int& i = it[u]; i < static_cast<int>(g[u].size()); ++i) {
            Arc& a = arcs[g[u][i]];
            if (a.cap > 1e-9 && level[a.to] == level[u] + 1) {
                double d = dfs(a.to, t, std::min(f, a.cap));
                if (d > 1e-9) {
                    a.cap -= d;
                    arcs[g[u][i] ^ 1].cap += d;
                    return d;
                }
            }
        }
        return 0;
    }

    double maxFlow(int s, int t) {
        double total = 0;
        while (bfs(s, t)) {
            std::fill(it.begin(), it.end(), 0);
            while (double f = dfs(s, t, 1e18)) total += f;
        }
        return total;
    }
};

}  // namespace

FlowAnalysis analyzeNetwork(const Scenario& sc, const std::vector<double>& roadFactor,
                            const std::vector<bool>& shelterOpen) {
    const int n = static_cast<int>(sc.nodes.size());
    const int S = n, T = n + 1;
    const double BIG = 1e12;
    FlowAnalysis fa;

    // People who must travel: everyone at a non-shelter node, plus anyone at a
    // shelter node beyond that shelter's capacity.
    std::vector<long long> mustTravel(n, 0);
    for (int i = 0; i < n; ++i) {
        long long stay = (sc.isShelter[i] && shelterOpen[i]) ? sc.shelterCapacity[i] : 0;
        mustTravel[i] = std::max(0LL, sc.population[i] - stay);
    }

    Dinic d(n + 2);
    for (size_t r = 0; r < sc.roads.size(); ++r) {
        double cap = sc.roads[r].capacityVehHr * roadFactor[r];
        if (cap <= 0) continue;
        d.addArc(sc.roads[r].a, sc.roads[r].b, cap, static_cast<int>(r));
        d.addArc(sc.roads[r].b, sc.roads[r].a, cap, static_cast<int>(r));
    }
    for (int i = 0; i < n; ++i) {
        if (mustTravel[i] > 0) d.addArc(S, i, BIG, -1);
        if (sc.isShelter[i] && shelterOpen[i] && sc.shelterCapacity[i] > 0) d.addArc(i, T, BIG, -1);
    }
    fa.maxFlowVehHr = d.maxFlow(S, T);

    // Min cut: road arcs leaving the set still reachable from the source.
    std::vector<bool> seen(n + 2, false);
    std::queue<int> q;
    seen[S] = true;
    q.push(S);
    while (!q.empty()) {
        int u = q.front();
        q.pop();
        for (int id : d.g[u])
            if (d.arcs[id].cap > 1e-9 && !seen[d.arcs[id].to]) {
                seen[d.arcs[id].to] = true;
                q.push(d.arcs[id].to);
            }
    }
    for (int u = 0; u < n; ++u) {
        if (!seen[u]) continue;
        for (int id : d.g[u]) {
            const auto& a = d.arcs[id];
            if ((id % 2) == 0 && a.road >= 0 && a.to < n && !seen[a.to] &&
                std::find(fa.cutRoads.begin(), fa.cutRoads.end(), a.road) == fa.cutRoads.end())
                fa.cutRoads.push_back(a.road);
        }
    }

    // Travel bound: each zone needs at least its free-flow shortest trip.
    // Only zones that can reach a shelter count toward the vehicle total.
    for (int src = 0; src < n; ++src) {
        if (mustTravel[src] <= 0) continue;
        std::vector<int> dist(n, INT_MAX);
        using Item = std::pair<int, int>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
        dist[src] = 0;
        pq.push({0, src});
        int best = INT_MAX;
        while (!pq.empty()) {
            auto [t, u] = pq.top();
            pq.pop();
            if (t > dist[u]) continue;
            if (u != src && sc.isShelter[u] && shelterOpen[u] && sc.shelterCapacity[u] > 0) {
                best = t;
                break;
            }
            for (size_t r = 0; r < sc.roads.size(); ++r) {
                const Road& road = sc.roads[r];
                if (roadFactor[r] <= 0 || (road.a != u && road.b != u)) continue;
                int v = road.a == u ? road.b : road.a;
                if (t + road.travelMin < dist[v]) {
                    dist[v] = t + road.travelMin;
                    pq.push({dist[v], v});
                }
            }
        }
        if (best == INT_MAX) fa.unreachable.push_back(src);
        else {
            fa.travelBoundMin = std::max(fa.travelBoundMin, best);
            fa.vehicles += static_cast<long long>(std::ceil(mustTravel[src] / sc.occupancy - 1e-9));
        }
    }

    fa.flowBoundMin = fa.maxFlowVehHr > 0 ? 60.0 * fa.vehicles / fa.maxFlowVehHr : 0;
    fa.lowerBoundMin = std::max(fa.flowBoundMin, static_cast<double>(fa.travelBoundMin));
    return fa;
}
