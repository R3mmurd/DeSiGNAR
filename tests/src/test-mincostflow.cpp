/*
  This file is part of Designar.

  Author: Alejandro Mujica (aledrums@gmail.com)
*/

#include <cassert>
#include <iostream>
#include <cmath>
#include <vector>
#include <random>
#include <limits>

#include <graph.hpp>
#include <mincostflow.hpp>

using namespace std;
using namespace Designar;

using DGT = Digraph<McfNodeAttributes, McfArcAttributes>;

namespace
{
    DGT::Arc* add_arc(DGT& g, DGT::Node* s, DGT::Node* t, real_t cost,
                      real_t lower, real_t capacity)
    {
        auto a = g.insert_arc(s, t);
        a->get_info().cost = cost;
        a->get_info().lower = lower;
        a->get_info().capacity = capacity;
        return a;
    }

    void set_supply(DGT::Node* p, real_t supply)
    {
        p->get_info().supply = supply;
    }

    // A small independent oracle (successive shortest augmenting paths,
    // Bellman-Ford on the residual graph -- Ahuja/Magnanti/Orlin, 1993,
    // ch. 9), used only for differential testing. Deliberately unrelated to
    // NetworkSimplex's own code path. Only valid for instances without
    // negative-cost cycles: it does not guard against them, so the
    // negative-cost batteries below use acyclic graphs only.
    struct OracleArc
    {
        int u, v;
        long long cap;
        long long cost;
        int rev;
    };

    struct Oracle
    {
        int n;
        vector<vector<OracleArc>> adj;

        explicit Oracle(int n_) : n(n_), adj(n_) {}

        void add_edge(int u, int v, long long cap, long long cost)
        {
            adj[u].push_back({u, v, cap, cost, (int)adj[v].size()});
            adj[v].push_back({v, u, 0, -cost, (int)adj[u].size() - 1});
        }

        pair<bool, long long> min_cost_flow(const vector<long long>& supply)
        {
            long long total_cost = 0;
            int S = n, T = n + 1;
            vector<vector<OracleArc>> full = adj;
            full.push_back({});
            full.push_back({});

            for (int i = 0; i < n; ++i)
            {
                if (supply[i] > 0)
                {
                    full[S].push_back({S, i, supply[i], 0, (int)full[i].size()});
                    full[i].push_back({i, S, 0, 0, (int)full[S].size() - 1});
                }
                else if (supply[i] < 0)
                {
                    full[i].push_back({i, T, -supply[i], 0, (int)full[T].size()});
                    full[T].push_back({T, i, 0, 0, (int)full[i].size() - 1});
                }
            }

            int N = n + 2;

            for (;;)
            {
                vector<long long> dist(N, numeric_limits<long long>::max());
                vector<int> pu(N, -1), pe(N, -1);
                dist[S] = 0;
                bool updated = true;
                int iter = 0;

                while (updated && iter < N)
                {
                    updated = false;

                    for (int u = 0; u < N; ++u)
                    {
                        if (dist[u] == numeric_limits<long long>::max())
                            continue;

                        for (int ei = 0; ei < (int)full[u].size(); ++ei)
                        {
                            auto& e = full[u][ei];

                            if (e.cap <= 0)
                                continue;

                            if (dist[u] + e.cost < dist[e.v])
                            {
                                dist[e.v] = dist[u] + e.cost;
                                pu[e.v] = u;
                                pe[e.v] = ei;
                                updated = true;
                            }
                        }
                    }

                    ++iter;
                }

                if (dist[T] == numeric_limits<long long>::max())
                    break;

                long long push = numeric_limits<long long>::max();
                int v = T;

                while (v != S)
                {
                    int u = pu[v];
                    int ei = pe[v];
                    push = min(push, full[u][ei].cap);
                    v = u;
                }

                v = T;

                while (v != S)
                {
                    int u = pu[v];
                    int ei = pe[v];
                    full[u][ei].cap -= push;
                    int rev = full[u][ei].rev;
                    full[v][rev].cap += push;
                    total_cost += push * full[u][ei].cost;
                    v = u;
                }
            }

            for (auto& e : full[S])
            {
                if (e.cap > 0)
                    return {false, 0};
            }

            return {true, total_cost};
        }
    };

    // A random instance described as plain data, so the very same
    // instance can be rebuilt in a different insertion order and fed to
    // the oracle. Feasible by construction: a hidden flow x in [l, u]
    // is drawn first and the node balances are derived from it.
    struct ArcData
    {
        int u, v;
        long long cost, lower, cap;
    };

    struct InstData
    {
        int n = 0;
        vector<ArcData> arcs;
        vector<long long> supply;
    };

    InstData random_feasible(mt19937& rng, int n, int m, bool negative,
                             bool dag, bool with_lower,
                             long long cost_scale = 1, long long cap_scale = 1)
    {
        InstData d;
        d.n = n;
        d.supply.assign(n, 0);

        for (int k = 0; k < m; ++k)
        {
            int u = (int)(rng() % n);
            int v = (int)(rng() % n);

            if (u == v)
                continue;

            if (dag && u > v)
                swap(u, v);

            long long cap = (1 + (long long)(rng() % 10)) * cap_scale;
            long long cost =
                ((long long)(rng() % 16) - (negative ? 10 : 0)) * cost_scale;
            long long lower =
                (with_lower && rng() % 3 == 0) ? (long long)(rng() % (cap + 1))
                                               : 0;
            long long x = lower + (long long)(rng() % (cap - lower + 1));
            d.arcs.push_back({u, v, cost, lower, cap});
            d.supply[u] += x;
            d.supply[v] -= x;
        }

        return d;
    }

    // Builds the graph with nodes/arcs inserted in the given orders.
    DGT::Node* build_graph(DGT& g, const InstData& d,
                           const vector<int>& node_order,
                           const vector<int>& arc_order,
                           vector<DGT::Node*>& nodes)
    {
        nodes.assign(d.n, nullptr);

        for (int i : node_order)
            nodes[i] = g.insert_node();

        for (int i = 0; i < d.n; ++i)
            nodes[i]->get_info().supply = (real_t)d.supply[i];

        for (int k : arc_order)
        {
            const ArcData& a = d.arcs[k];
            add_arc(g, nodes[a.u], nodes[a.v], (real_t)a.cost,
                    (real_t)a.lower, (real_t)a.cap);
        }

        return nodes.empty() ? nullptr : nodes[0];
    }

    // Oracle cost for an instance with lower bounds, via the standard
    // shift x' = x - l.
    pair<bool, long long> oracle_cost(const InstData& d)
    {
        Oracle oracle(d.n);
        vector<long long> supply = d.supply;
        long long offset = 0;

        for (const ArcData& a : d.arcs)
        {
            oracle.add_edge(a.u, a.v, a.cap - a.lower, a.cost);
            supply[a.u] -= a.lower;
            supply[a.v] += a.lower;
            offset += a.cost * a.lower;
        }

        auto r = oracle.min_cost_flow(supply);
        return {r.first, r.second + offset};
    }

    vector<int> identity(int k)
    {
        vector<int> p(k);

        for (int i = 0; i < k; ++i)
            p[i] = i;

        return p;
    }
} // end anonymous namespace

int main()
{
    // Deterministic cases with a known, hand-verifiable solution.

    // A single arc: flow equals supply/demand, cost is direct.
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 10);
        set_supply(t, -10);
        auto a = add_arc(g, s, t, 3, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(res.total_cost - 30) < 1e-6);
        assert(fabs(*res.flow.search(a) - 10) < 1e-6);
    }

    // Two parallel routes of different cost: the cheaper one is used
    // first, up to its capacity.
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 10);
        set_supply(t, -10);
        auto cheap = add_arc(g, s, t, 1, 0, 6);
        auto expensive = add_arc(g, s, t, 5, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g, 1e-9, 0, 0, true);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(res.total_cost - 26) < 1e-6);
        assert(fabs(*res.flow.search(cheap) - 6) < 1e-6);
        assert(fabs(*res.flow.search(expensive) - 4) < 1e-6);
    }

    // Transshipment network: an interior node with zero balance must
    // pass every unit through, unmodified.
    {
        DGT g;
        auto s = g.insert_node();
        auto mid = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 5);
        set_supply(mid, 0);
        set_supply(t, -5);
        add_arc(g, s, mid, 2, 0, 100);
        add_arc(g, mid, t, 3, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g, 1e-9, 0, 0, true);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(res.total_cost - 25) < 1e-6);
        assert(fabs(*res.potentials.search(mid) -
                    *res.potentials.search(s) + 2) < 1e-6);
    }

    // Multiple sources and sinks: cheap direct routes are preferred
    // over expensive cross routes.
    {
        DGT g;
        auto s1 = g.insert_node();
        auto s2 = g.insert_node();
        auto t1 = g.insert_node();
        auto t2 = g.insert_node();
        set_supply(s1, 10);
        set_supply(s2, 10);
        set_supply(t1, -10);
        set_supply(t2, -10);
        add_arc(g, s1, t1, 1, 0, 100);
        add_arc(g, s2, t2, 1, 0, 100);
        add_arc(g, s1, t2, 100, 0, 100);
        add_arc(g, s2, t1, 100, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(res.total_cost - 20) < 1e-6);
    }

    // Costs zero: any feasible assignment is optimal; the algorithm
    // must still terminate deterministically.
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 7);
        set_supply(t, -7);
        add_arc(g, s, t, 0, 0, 4);
        add_arc(g, s, t, 0, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(res.total_cost) < 1e-6);
    }

    // Lower bounds: an arc forced to carry a minimum flow.
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 10);
        set_supply(t, -10);
        auto forced = add_arc(g, s, t, 1, 4, 100);
        add_arc(g, s, t, 10, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::OPTIMAL);
        assert(*res.flow.search(forced) >= 4 - 1e-6);
        assert(fabs(*res.flow.search(forced) - 10) < 1e-6);
        assert(fabs(res.total_cost - 10) < 1e-6);
    }

    // Antiparallel arcs (u->v and v->u both present): each keeps its
    // own direction and attributes independently.
    {
        DGT g;
        auto u = g.insert_node();
        auto v = g.insert_node();
        set_supply(u, 5);
        set_supply(v, -5);
        auto forward = add_arc(g, u, v, 2, 0, 100);
        add_arc(g, v, u, 1, 0, 100); // unused in the optimal solution

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(*res.flow.search(forward) - 5) < 1e-6);
        assert(fabs(res.total_cost - 10) < 1e-6);
    }

    // Parallel arcs: the algorithm must tell arcs with identical
    // endpoints apart (each keeps its own flow value).
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 8);
        set_supply(t, -8);
        auto a1 = add_arc(g, s, t, 1, 0, 3);
        auto a2 = add_arc(g, s, t, 1, 0, 3);
        auto a3 = add_arc(g, s, t, 1, 0, 3);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::OPTIMAL);
        real_t total_flow = *res.flow.search(a1) + *res.flow.search(a2) +
                            *res.flow.search(a3);
        assert(fabs(total_flow - 8) < 1e-6);
        assert(fabs(res.total_cost - 8) < 1e-6);
    }

    // Disconnected graph: no arc at all between supply and demand ->
    // INFEASIBLE, not a crash or a wrong "optimal".
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 5);
        set_supply(t, -5);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::INFEASIBLE);
    }

    // Corte con capacidad insuficiente: every path from s to t is
    // capacity-starved -> INFEASIBLE.
    {
        DGT g;
        auto s = g.insert_node();
        auto mid = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 10);
        set_supply(mid, 0);
        set_supply(t, -10);
        add_arc(g, s, mid, 1, 0, 3);
        add_arc(g, mid, t, 1, 0, 3);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::INFEASIBLE);
    }

    // Balance global incorrecto: sum(b_i) != 0 must be rejected before
    // any pivoting is attempted.
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 5);
        set_supply(t, -3);
        add_arc(g, s, t, 1, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::INVALID_INPUT);
    }

    // l > u on some arc must also be rejected as INVALID_INPUT.
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 5);
        set_supply(t, -5);
        add_arc(g, s, t, 1, 10, 2); // lower > upper

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::INVALID_INPUT);
    }

    // An undirected Graph must be rejected: network simplex requires a
    // Digraph (see NetworkSimplex's class docs).
    {
        using UGT = Graph<McfNodeAttributes, McfArcAttributes>;
        UGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        s->get_info().supply = 5;
        t->get_info().supply = -5;
        auto a = g.insert_arc(s, t);
        a->get_info().cost = 1;
        a->get_info().lower = 0;
        a->get_info().capacity = 100;

        NetworkSimplex<UGT> solver;
        auto res = solver.solve(g);
        assert(res.status == McfStatus::INVALID_INPUT);
    }

    // Instancia degenerada (theta == 0): a tie between two equal-cost
    // routes forces a zero-flow pivot; the algorithm must still reach
    // optimality (Bland's rule guarantees finite termination) and every
    // invariant must hold after every single pivot.
    {
        DGT g;
        auto n0 = g.insert_node();
        auto n1 = g.insert_node();
        auto n2 = g.insert_node();
        auto n3 = g.insert_node();
        set_supply(n0, 10);
        set_supply(n1, 0);
        set_supply(n2, 0);
        set_supply(n3, -10);
        add_arc(g, n0, n1, 1, 0, 10);
        add_arc(g, n1, n2, 1, 0, 10);
        add_arc(g, n2, n3, 1, 0, 10);
        add_arc(g, n0, n3, 3, 0, 10);
        add_arc(g, n0, n2, 2, 0, 10);
        add_arc(g, n1, n3, 2, 0, 10);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g, 1e-9, 0, 0, true);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(res.total_cost - 30) < 1e-6);
    }

    // Deep tree restructuring: a saturated multi-hop chain forces a
    // pivot whose fundamental cycle spans several tree levels, testing
    // the parent-chain reversal beyond the trivial depth-1 case.
    {
        DGT g;
        vector<DGT::Node*> nd;

        for (int i = 0; i < 6; ++i)
            nd.push_back(g.insert_node());

        set_supply(nd[0], 10);
        set_supply(nd[5], -10);

        for (int i = 0; i < 5; ++i)
        {
            add_arc(g, nd[i], nd[i + 1], 1, 0, 4);
        }

        add_arc(g, nd[0], nd[5], 8, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g, 1e-9, 0, 0, true);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(res.total_cost - 68) < 1e-6);
    }

    // Negative costs without a residual negative cycle (a DAG: no
    // cycle at all can exist): a longer, cheaper (net-negative-cost)
    // detour must be preferred.
    {
        DGT g;
        vector<DGT::Node*> nd;

        for (int i = 0; i < 4; ++i)
            nd.push_back(g.insert_node());

        set_supply(nd[0], 8);
        set_supply(nd[3], -8);

        auto direct = add_arc(g, nd[0], nd[3], 1, 0, 100);
        auto leg1 = add_arc(g, nd[0], nd[1], -5, 0, 100);
        add_arc(g, nd[1], nd[2], -5, 0, 100);
        add_arc(g, nd[2], nd[3], -5, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g, 1e-9, 0, 0, true);
        assert(res.status == McfStatus::OPTIMAL);
        assert(fabs(res.total_cost - (-120)) < 1e-6);
        assert(fabs(*res.flow.search(direct)) < 1e-6);
        assert(fabs(*res.flow.search(leg1) - 8) < 1e-6);
    }

    // Reproducibility: solving the same instance twice with the same
    // pivot rule (the only one implemented, Bland's) must produce
    // identical iteration counts and flows.
    {
        DGT g;
        auto n0 = g.insert_node();
        auto n1 = g.insert_node();
        auto n2 = g.insert_node();
        auto n3 = g.insert_node();
        set_supply(n0, 10);
        set_supply(n1, 0);
        set_supply(n2, 0);
        set_supply(n3, -10);
        auto a01 = add_arc(g, n0, n1, 1, 0, 10);
        add_arc(g, n1, n2, 1, 0, 10);
        add_arc(g, n2, n3, 1, 0, 10);
        add_arc(g, n0, n3, 3, 0, 10);
        add_arc(g, n0, n2, 2, 0, 10);
        add_arc(g, n1, n3, 2, 0, 10);

        NetworkSimplex<DGT> solver1;
        auto res1 = solver1.solve(g);
        NetworkSimplex<DGT> solver2;
        auto res2 = solver2.solve(g);

        assert(res1.iterations == res2.iterations);
        assert(fabs(res1.total_cost - res2.total_cost) < 1e-9);
        assert(fabs(*res1.flow.search(a01) - *res2.flow.search(a01)) < 1e-9);
    }

    // Integrality: every supply, cost, lower bound and capacity integer
    // -> the optimal flow on every arc must come out integer too (no
    // rounding artifacts from the underlying real_t arithmetic).
    {
        DGT g;
        auto n0 = g.insert_node();
        auto n1 = g.insert_node();
        auto n2 = g.insert_node();
        set_supply(n0, 17);
        set_supply(n1, -9);
        set_supply(n2, -8);
        auto a1 = add_arc(g, n0, n1, 3, 2, 11);
        auto a2 = add_arc(g, n0, n2, 5, 0, 100);
        auto a3 = add_arc(g, n1, n2, 1, 0, 5);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g, 1e-9, 0, 0, true);
        assert(res.status == McfStatus::OPTIMAL);

        for (DGT::Arc* a : {a1, a2, a3})
        {
            real_t f = *res.flow.search(a);
            assert(fabs(f - std::round(f)) < 1e-6);
        }
    }

    // Capacity monotonicity: raising one arc's capacity can never make
    // the optimal cost of a minimization problem worse.
    {
        auto build_and_solve = [](real_t cap)
        {
            DGT g;
            auto s = g.insert_node();
            auto t = g.insert_node();
            set_supply(s, 10);
            set_supply(t, -10);
            add_arc(g, s, t, 1, 0, cap);
            add_arc(g, s, t, 5, 0, 100);
            NetworkSimplex<DGT> solver;
            return solver.solve(g);
        };

        auto low_cap = build_and_solve(3);
        auto high_cap = build_and_solve(9);
        assert(low_cap.status == McfStatus::OPTIMAL);
        assert(high_cap.status == McfStatus::OPTIMAL);
        assert(high_cap.total_cost <= low_cap.total_cost + 1e-9);
    }

    // A zero-capacity arc must never change the optimal cost: it can
    // never carry flow, so it is equivalent to not being there at all.
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 6);
        set_supply(t, -6);
        add_arc(g, s, t, 4, 0, 100);

        NetworkSimplex<DGT> solver_without;
        auto without = solver_without.solve(g);

        add_arc(g, s, t, 1, 0, 0); // zero-capacity: unusable

        NetworkSimplex<DGT> solver_with;
        auto with = solver_with.solve(g);

        assert(without.status == McfStatus::OPTIMAL);
        assert(with.status == McfStatus::OPTIMAL);
        assert(fabs(without.total_cost - with.total_cost) < 1e-9);
    }

    // Renaming invariance: inserting the same nodes/arcs in a different
    // order (the closest equivalent here to renaming, since DeSiGNAR
    // nodes are identified by pointer, not by a user-chosen name) must
    // not change the optimal cost.
    {
        auto cost_of_order = [](bool reversed)
        {
            DGT g;
            vector<DGT::Node*> nd(4);

            if (!reversed)
            {
                for (int i = 0; i < 4; ++i) nd[i] = g.insert_node();
            }
            else
            {
                for (int i = 3; i >= 0; --i) nd[i] = g.insert_node();
            }

            set_supply(nd[0], 6);
            set_supply(nd[3], -6);
            add_arc(g, nd[0], nd[1], 1, 0, 100);
            add_arc(g, nd[1], nd[2], 1, 0, 100);
            add_arc(g, nd[2], nd[3], 1, 0, 100);
            add_arc(g, nd[0], nd[3], 10, 0, 100);

            NetworkSimplex<DGT> solver;
            return solver.solve(g).total_cost;
        };

        real_t forward_cost = cost_of_order(false);
        real_t reversed_cost = cost_of_order(true);
        assert(fabs(forward_cost - reversed_cost) < 1e-9);
    }

    // Differential testing against an independent oracle: a moderate
    // random battery, non-negative costs only (see
    // the Oracle class docs above), checked for status agreement and
    // matching objective value on every instance.
    {
        mt19937 rng(20260817);
        int trials = 60;

        for (int trial = 0; trial < trials; ++trial)
        {
            int n = 3 + (int)(rng() % 6);
            int max_arcs = n * (n - 1);
            int m = 1 + (int)(rng() % max_arcs);

            vector<long long> supply(n, 0);
            uniform_int_distribution<int> cost_dist(0, 15);
            uniform_int_distribution<int> cap_dist(1, 10);

            DGT g;
            vector<DGT::Node*> nodes(n);

            for (int i = 0; i < n; ++i)
                nodes[i] = g.insert_node();

            Oracle oracle(n);

            for (int k = 0; k < m; ++k)
            {
                int u = (int)(rng() % n);
                int v = (int)(rng() % n);

                if (u == v)
                    continue;

                long long cost = cost_dist(rng);
                long long cap = cap_dist(rng);

                add_arc(g, nodes[u], nodes[v], (real_t)cost, 0, (real_t)cap);
                oracle.add_edge(u, v, cap, cost);
            }

            vector<int> perm(n);

            for (int i = 0; i < n; ++i)
                perm[i] = i;

            shuffle(perm.begin(), perm.end(), rng);

            int num_supply_nodes = 1 + (int)(rng() % (n / 2 == 0 ? 1 : n / 2));
            long long remaining = 5 + (int)(rng() % 20);
            long long total = 0;

            for (int i = 0; i < num_supply_nodes && i < n - 1; ++i)
            {
                long long s = 1 + (int)(rng() % remaining);
                supply[perm[i]] += s;
                total += s;
            }

            vector<int> sinks;

            for (int i = num_supply_nodes; i < n; ++i)
                sinks.push_back(perm[i]);

            if (sinks.empty())
            {
                sinks.push_back(perm[num_supply_nodes % n]);
            }

            long long left = total;

            for (size_t i = 0; i < sinks.size(); ++i)
            {
                long long d = (i + 1 == sinks.size())
                                  ? left
                                  : left / (long long)(sinks.size() - i);
                supply[sinks[i]] -= d;
                left -= d;
            }

            for (int i = 0; i < n; ++i)
                nodes[i]->get_info().supply = (real_t)supply[i];

            auto oracle_result = oracle.min_cost_flow(supply);

            NetworkSimplex<DGT> solver;
            auto res = solver.solve(g, 1e-6, 0, 0, true);

            if (!oracle_result.first)
            {
                assert(res.status == McfStatus::INFEASIBLE);
            }
            else
            {
                assert(res.status == McfStatus::OPTIMAL);
                assert(fabs(res.total_cost - (real_t)oracle_result.second) <
                      1e-3);
            }
        }
    }

    // Randomized batteries on feasible-by-construction instances, with
    // lower bounds, checked against (a) the independent oracle, (b) the
    // pivot-by-pivot invariants, and (c) the solver-independent
    // optimality certificate (feasibility + complementary slackness +
    // strong duality). Three families: non-negative costs, negative
    // costs on acyclic graphs (no negative cycle can exist), and
    // general graphs with lower bounds.
    {
        mt19937 rng(20261001);

        struct Family
        {
            const char* name;
            bool negative, dag, lower;
            int trials;
        };

        const Family families[] = {{"nonneg", false, false, false, 150},
                                   {"negative-dag", true, true, false, 150},
                                   {"lower-bounds", false, false, true, 150}};

        for (const Family& f : families)
        {
            for (int trial = 0; trial < f.trials; ++trial)
            {
                int n = 3 + (int)(rng() % 10);
                int m = 2 + (int)(rng() % (3 * n));
                InstData d = random_feasible(rng, n, m, f.negative, f.dag,
                                             f.lower);
                auto expected = oracle_cost(d);
                assert(expected.first); // feasible by construction

                DGT g;
                vector<DGT::Node*> nodes;
                build_graph(g, d, identity(n), identity((int)d.arcs.size()),
                            nodes);

                NetworkSimplex<DGT> solver;
                auto res = solver.solve(g, 1e-9, 0, 0, true);
                assert(res.status == McfStatus::OPTIMAL);
                assert(fabs(res.total_cost - (real_t)expected.second) < 1e-6);

                std::string why;
                bool certified = solver.certify(g, res, why);
                if (!certified)
                    cerr << f.name << " trial " << trial << ": " << why << "\n";
                assert(certified);

                // Integrality: integer data -> integer optimal flow.
                g.for_each_arc(
                    [&](DGT::Arc* a)
                    {
                        real_t x = *res.flow.search(a);
                        assert(fabs(x - std::round(x)) < 1e-6);
                    });

                // Insertion-order invariance: shuffled node and arc
                // order gives the same optimal cost.
                vector<int> np = identity(n);
                vector<int> ap = identity((int)d.arcs.size());
                shuffle(np.begin(), np.end(), rng);
                shuffle(ap.begin(), ap.end(), rng);
                DGT g2;
                vector<DGT::Node*> nodes2;
                build_graph(g2, d, np, ap, nodes2);
                NetworkSimplex<DGT> solver2;
                auto res2 = solver2.solve(g2);
                assert(res2.status == McfStatus::OPTIMAL);
                assert(fabs(res2.total_cost - res.total_cost) < 1e-6);

                // Capacity monotonicity: widening one arc cannot raise
                // the optimal cost.
                if (!d.arcs.empty())
                {
                    InstData wider = d;
                    wider.arcs[rng() % wider.arcs.size()].cap += 5;
                    DGT g3;
                    vector<DGT::Node*> nodes3;
                    build_graph(g3, wider, identity(n),
                                identity((int)wider.arcs.size()), nodes3);
                    NetworkSimplex<DGT> solver3;
                    auto res3 = solver3.solve(g3);
                    assert(res3.status == McfStatus::OPTIMAL);
                    assert(res3.total_cost <= res.total_cost + 1e-6);
                }
            }
        }
    }

    // Large magnitudes (costs up to ~1e6, capacities up to ~1e8): the
    // automatic big-M and the tolerance logic must still give the exact
    // optimum, with a valid certificate.
    {
        mt19937 rng(20261002);

        for (int trial = 0; trial < 60; ++trial)
        {
            int n = 4 + (int)(rng() % 8);
            InstData d = random_feasible(rng, n, 3 * n, trial % 2 == 0,
                                         trial % 2 == 0, false, 100000,
                                         10000000);
            auto expected = oracle_cost(d);
            assert(expected.first);

            DGT g;
            vector<DGT::Node*> nodes;
            build_graph(g, d, identity(n), identity((int)d.arcs.size()),
                        nodes);

            NetworkSimplex<DGT> solver;
            auto res = solver.solve(g, 1e-9, 0, 0, true);
            assert(res.status == McfStatus::OPTIMAL);
            assert(fabs(res.total_cost - (real_t)expected.second) <
                   1e-9 * fabs((real_t)expected.second) + 1e-3);
            std::string why;
            bool certified = solver.certify(g, res, why);
            if (!certified)
                cerr << "large-magnitude trial " << trial << ": " << why << "\n";
            assert(certified);
        }
    }

    // The certificate must reject tampered results (it is only evidence
    // if it can fail).
    {
        DGT g;
        auto s = g.insert_node();
        auto t = g.insert_node();
        set_supply(s, 10);
        set_supply(t, -10);
        auto cheap = add_arc(g, s, t, 1, 0, 6);
        auto expensive = add_arc(g, s, t, 5, 0, 100);

        NetworkSimplex<DGT> solver;
        auto res = solver.solve(g);
        std::string why;
        assert(solver.certify(g, res, why));

        // Suboptimal but feasible flow: 5 + 5 instead of 6 + 4.
        *res.flow.search(cheap) = 5;
        *res.flow.search(expensive) = 5;
        assert(!solver.certify(g, res, why));

        // Infeasible flow (violates conservation).
        *res.flow.search(cheap) = 6;
        *res.flow.search(expensive) = 3;
        assert(!solver.certify(g, res, why));
    }

    cout << "Everything ok!\n";

    return 0;
}
