/*
  This file is part of Designar.

  Author: Alejandro Mujica (aledrums@gmail.com)
*/

/** @file benchmark_mincostflow.cpp
    @brief Reproducible experimental protocol for NetworkSimplex
    (include/mincostflow.hpp). Not part of the library's test suite.

    Generates random instances over six families, and for EVERY instance:
      - solves it `REPS` times and records the median wall-clock time;
      - re-solves it with check_invariants=true (when n <= INVARIANT_MAX_N)
        and requires the same status and objective;
      - verifies the result with NetworkSimplex::certify (primal
        feasibility + complementary slackness + strong duality), which
        shares no code with the pivoting path;
      - compares status and objective against an independent oracle
        (successive shortest paths with SPFA on the residual graph).
    One CSV row per instance goes to stdout; the program exits with a
    non-zero status if any verification fails.

    Build and run from the repository root:

      g++ -std=c++17 -O2 -Iinclude -DDESIGNAR_VERSION=\"$(git rev-parse --short HEAD)\" \
          benchmarks/mincostflow/benchmark_mincostflow.cpp <src sources> -o benchmark_mincostflow
      ./benchmark_mincostflow > resultados.csv
      ./benchmark_mincostflow --dump instancias.txt > resultados.csv   # also dumps instances

    The generator is a pure function of (family, n, trial) and the
    master seed, so every row can be regenerated exactly. */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include <graph.hpp>
#include <mincostflow.hpp>

#ifndef DESIGNAR_VERSION
#define DESIGNAR_VERSION "unknown"
#endif

using namespace std;
using namespace Designar;

using DGT = Digraph<McfNodeAttributes, McfArcAttributes>;

namespace
{
    constexpr uint64_t MASTER_SEED = 20260817ULL;
    constexpr int REPS = 5;
    constexpr int INVARIANT_MAX_N = 100;

    uint64_t make_seed(const string& family, int n, int trial)
    {
        uint64_t h = MASTER_SEED;

        for (char c : family)
            h = h * 1000003ULL + (unsigned char)c;

        h = h * 1000003ULL + (uint64_t)n;
        h = h * 1000003ULL + (uint64_t)trial;
        return h;
    }

    struct ArcData
    {
        int u, v;
        long long cost, lower, cap;
    };

    // Instance as plain data: shared by the solver, the oracle and the
    // instance dump used for external validation.
    struct Instance
    {
        int n = 0;
        vector<ArcData> arcs;
        vector<long long> supply;
    };

    // Derives node balances from a hidden feasible flow so the instance
    // is feasible by construction. `density` is the probability that an
    // arc carries a non-zero hidden flow.
    void hidden_flow_supplies(Instance& d, mt19937_64& rng, int density_pct)
    {
        d.supply.assign(d.n, 0);

        for (const ArcData& a : d.arcs)
        {
            if ((int)(rng() % 100) >= density_pct)
                continue;

            long long x = a.lower + (long long)(rng() % (a.cap - a.lower + 1));
            d.supply[a.u] += x;
            d.supply[a.v] -= x;
        }
    }

    Instance build_sparse(int n, mt19937_64& rng)
    {
        Instance d;
        d.n = n;

        for (int k = 0; k < 4 * n; ++k)
        {
            int u = (int)(rng() % n), v = (int)(rng() % n);

            if (u == v)
                continue;

            d.arcs.push_back({u, v, (long long)(1 + rng() % 20), 0,
                              (long long)(15 + rng() % 46)});
        }

        hidden_flow_supplies(d, rng, 30);
        return d;
    }

    Instance build_dense(int n, mt19937_64& rng)
    {
        Instance d;
        d.n = n;

        for (int u = 0; u < n; ++u)
            for (int v = 0; v < n; ++v)
                if (u != v && (rng() % 100) < 40)
                    d.arcs.push_back({u, v, (long long)(1 + rng() % 20), 0,
                                      (long long)(5 + rng() % 26)});

        hidden_flow_supplies(d, rng, 15);
        return d;
    }

    // Acyclic graph (arcs only from lower to higher index) with costs in
    // [-10, 20]: negative costs, yet no negative cycle can exist.
    Instance build_negdag(int n, mt19937_64& rng)
    {
        Instance d;
        d.n = n;

        for (int k = 0; k < 4 * n; ++k)
        {
            int u = (int)(rng() % n), v = (int)(rng() % n);

            if (u == v)
                continue;

            if (u > v)
                swap(u, v);

            d.arcs.push_back({u, v, (long long)(rng() % 31) - 10, 0,
                              (long long)(15 + rng() % 46)});
        }

        hidden_flow_supplies(d, rng, 30);
        return d;
    }

    Instance build_grid(int n, mt19937_64& rng)
    {
        Instance d;
        int side = max(2, (int)llround(sqrt((double)n)));
        d.n = side * side;

        for (int r = 0; r < side; ++r)
            for (int c = 0; c < side; ++c)
            {
                int idx = r * side + c;

                if (c + 1 < side)
                    d.arcs.push_back({idx, idx + 1, (long long)(1 + rng() % 10), 0, 20});

                if (r + 1 < side)
                    d.arcs.push_back({idx, idx + side, (long long)(1 + rng() % 10), 0, 20});
            }

        // Right/down arcs only: supply at the top-left corner and demand
        // at the bottom-right one is what keeps every unit routable.
        long long total = 10 + (long long)(rng() % 16);
        d.supply.assign(d.n, 0);
        d.supply[0] = total;
        d.supply[d.n - 1] = -total;
        return d;
    }

    Instance build_assignment(int n, mt19937_64& rng)
    {
        Instance d;
        int side = max(1, n / 2);
        d.n = 2 * side;
        d.supply.assign(d.n, 0);

        for (int i = 0; i < side; ++i)
            for (int j = 0; j < side; ++j)
                d.arcs.push_back({i, side + j, (long long)(1 + rng() % 30), 0, 1});

        for (int i = 0; i < side; ++i)
        {
            d.supply[i] = 1;
            d.supply[side + i] = -1;
        }

        return d;
    }

    // Ring with three successors per node and identical costs: many ties
    // in the ratio test, hence many pivots with theta = 0.
    Instance build_degenerate(int n, mt19937_64& rng)
    {
        Instance d;
        d.n = n;

        for (int u = 0; u < n; ++u)
            for (int k = 1; k <= 3; ++k)
                if ((u + k) % n != u)
                    d.arcs.push_back({u, (u + k) % n, 1, 0, 40});

        hidden_flow_supplies(d, rng, 30);
        return d;
    }

    Instance build_instance(const string& family, int n, mt19937_64& rng)
    {
        if (family == "sparse") return build_sparse(n, rng);
        if (family == "dense") return build_dense(n, rng);
        if (family == "negdag") return build_negdag(n, rng);
        if (family == "grid") return build_grid(n, rng);
        if (family == "assignment") return build_assignment(n, rng);
        if (family == "degenerate") return build_degenerate(n, rng);
        throw invalid_argument("unknown family: " + family);
    }

    // ---- Independent oracle: successive shortest paths (SPFA) --------

    struct OEdge
    {
        int to;
        long long cap, cost;
    };

    // Returns {feasible, optimal cost}. Valid when the residual graph
    // has no negative cycle (non-negative costs, or acyclic graphs).
    pair<bool, long long> oracle(const Instance& d)
    {
        int S = d.n, T = d.n + 1, N = d.n + 2;
        vector<OEdge> e;
        vector<vector<int>> adj(N);
        auto add = [&](int u, int v, long long cap, long long cost)
        {
            adj[u].push_back((int)e.size());
            e.push_back({v, cap, cost});
            adj[v].push_back((int)e.size());
            e.push_back({u, 0, -cost});
        };

        vector<long long> supply = d.supply;
        long long offset = 0, need = 0;

        for (const ArcData& a : d.arcs)
        {
            add(a.u, a.v, a.cap - a.lower, a.cost);
            supply[a.u] -= a.lower;
            supply[a.v] += a.lower;
            offset += a.cost * a.lower;
        }

        for (int i = 0; i < d.n; ++i)
        {
            if (supply[i] > 0)
            {
                add(S, i, supply[i], 0);
                need += supply[i];
            }
            else if (supply[i] < 0)
                add(i, T, -supply[i], 0);
        }

        const long long INF = numeric_limits<long long>::max() / 4;
        long long cost = 0, sent = 0;

        for (;;)
        {
            vector<long long> dist(N, INF);
            vector<int> pe(N, -1);
            vector<char> inq(N, 0);
            deque<int> q;
            dist[S] = 0;
            q.push_back(S);

            while (!q.empty())
            {
                int u = q.front();
                q.pop_front();
                inq[u] = 0;

                for (int id : adj[u])
                    if (e[id].cap > 0 && dist[u] + e[id].cost < dist[e[id].to])
                    {
                        dist[e[id].to] = dist[u] + e[id].cost;
                        pe[e[id].to] = id;

                        if (!inq[e[id].to])
                        {
                            inq[e[id].to] = 1;
                            q.push_back(e[id].to);
                        }
                    }
            }

            if (dist[T] >= INF)
                break;

            long long push = INF;

            for (int v = T; v != S; v = e[pe[v] ^ 1].to)
                push = min(push, e[pe[v]].cap);

            for (int v = T; v != S; v = e[pe[v] ^ 1].to)
            {
                e[pe[v]].cap -= push;
                e[pe[v] ^ 1].cap += push;
            }

            cost += push * dist[T];
            sent += push;
        }

        return {sent == need, cost + offset};
    }

    // ---- Solver glue ---------------------------------------------------

    void build_graph(DGT& g, const Instance& d)
    {
        vector<DGT::Node*> nodes(d.n);

        for (int i = 0; i < d.n; ++i)
        {
            nodes[i] = g.insert_node();
            nodes[i]->get_info().supply = (real_t)d.supply[i];
        }

        for (const ArcData& a : d.arcs)
        {
            auto arc = g.insert_arc(nodes[a.u], nodes[a.v]);
            arc->get_info().cost = (real_t)a.cost;
            arc->get_info().lower = (real_t)a.lower;
            arc->get_info().capacity = (real_t)a.cap;
        }
    }

    void dump_instance(ostream& out, int id, const Instance& d)
    {
        out << id << ' ' << d.n << ' ' << d.arcs.size() << '\n';

        for (int i = 0; i < d.n; ++i)
            out << d.supply[i] << (i + 1 < d.n ? ' ' : '\n');

        for (const ArcData& a : d.arcs)
            out << a.u << ' ' << a.v << ' ' << a.lower << ' ' << a.cap << ' '
                << a.cost << '\n';
    }
} // end anonymous namespace

int main(int argc, char** argv)
{
    ofstream dump;

    for (int i = 1; i + 1 < argc; ++i)
        if (string(argv[i]) == "--dump")
            dump.open(argv[i + 1]);

    vector<string> families = {"sparse", "dense", "negdag",
                               "grid",   "assignment", "degenerate"};
    vector<int> sizes = {10, 25, 50, 100, 200};
    int trials_per_size = 20;

    cout << "instance_id,family,seed,nodes,arcs,density,status,"
            "objective_value,runtime_seconds,iterations,degenerate_pivots,"
            "nondegenerate_pivots,entering_arc_rule,anti_cycling_rule,"
            "designar_version,runtime_reps,invariants_checked,certified,"
            "oracle_agrees\n";

    int instance_id = 0, failures = 0;

    for (const string& family : families)
        for (int n : sizes)
            for (int trial = 0; trial < trials_per_size; ++trial)
            {
                uint64_t seed = make_seed(family, n, trial);
                mt19937_64 rng(seed);
                Instance inst = build_instance(family, n, rng);
                ++instance_id;

                if (dump.is_open())
                    dump_instance(dump, instance_id, inst);

                DGT g;
                build_graph(g, inst);
                int actual_n = inst.n, m = (int)inst.arcs.size();
                real_t density = actual_n > 1
                                     ? (real_t)m / (real_t)(actual_n * (actual_n - 1))
                                     : 0.0;

                // Timed solves: median of REPS runs.
                vector<double> times;
                NetworkSimplex<DGT>::Result res;
                NetworkSimplex<DGT> solver;

                for (int r = 0; r < REPS; ++r)
                {
                    auto t0 = chrono::steady_clock::now();
                    res = solver.solve(g);
                    auto t1 = chrono::steady_clock::now();
                    times.push_back(chrono::duration<double>(t1 - t0).count());
                }

                sort(times.begin(), times.end());
                double elapsed = times[REPS / 2];

                // Verification (untimed).
                int inv_checked = -1;

                if (actual_n <= INVARIANT_MAX_N)
                {
                    NetworkSimplex<DGT> s2;
                    auto r2 = s2.solve(g, 1e-9, 0, 0, true);
                    inv_checked = (r2.status == res.status &&
                                   fabs(r2.total_cost - res.total_cost) < 1e-6)
                                      ? 1
                                      : 0;
                }

                auto expected = oracle(inst);
                bool agrees =
                    expected.first == res.is_optimal() &&
                    (!expected.first ||
                     fabs(res.total_cost - (real_t)expected.second) < 1e-6);

                int certified = -1; // not applicable when infeasible

                if (res.is_optimal())
                {
                    string why;
                    certified = solver.certify(g, res, why) ? 1 : 0;

                    if (!certified)
                        cerr << "instance " << instance_id << ": " << why << '\n';
                }

                if (inv_checked == 0 || certified == 0 || !agrees)
                {
                    ++failures;
                    cerr << "VERIFICATION FAILURE on instance " << instance_id
                         << " (" << family << ", n=" << actual_n << ")\n";
                }

                cout << instance_id << ',' << family << ',' << seed << ','
                     << actual_n << ',' << m << ',' << fixed
                     << setprecision(6) << density << ','
                     << (int)res.status << ',' << res.total_cost << ','
                     << setprecision(9) << elapsed << ',' << res.iterations
                     << ',' << res.degenerate_pivots << ','
                     << (res.iterations - res.degenerate_pivots)
                     << ",bland,bland," << DESIGNAR_VERSION << ',' << REPS
                     << ',' << inv_checked << ',' << certified << ','
                     << (agrees ? 1 : 0) << '\n';
            }

    cerr << instance_id << " instances, " << failures
         << " verification failures\n";
    return failures == 0 ? 0 : 1;
}
