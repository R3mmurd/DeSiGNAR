/*
  This file is part of Designar.

  Author: Alejandro Mujica (aledrums@gmail.com)
*/

/** @file mincostflow.hpp
    @brief Primal network simplex for the capacitated minimum-cost flow
    problem: min sum(c_ij * x_ij) subject to flow conservation at every
    node (b_i) and l_ij <= x_ij <= u_ij on every arc. A basic feasible
    solution is represented combinatorially -- as a spanning tree of
    basic arcs plus a partition of the remaining arcs into those sitting
    at their lower bound and those sitting at their upper bound -- never
    as an explicit basis matrix (Ahuja, Magnanti & Orlin, 1993, ch. 11).
    @ingroup Algorithms
*/

#pragma once

#include <string>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include <array.hpp>
#include <map.hpp>
#include <graphutilities.hpp>

namespace Designar
{
    /** Outcome of a NetworkSimplex::solve() call. UNBOUNDED is part of
        the state space the public API exposes but, because this
        implementation requires every arc's capacity to be finite (see
        the class-level "Limitations" note below), it can never actually
        be produced by solve() -- it is kept for API completeness and as
        an extension point should a future version add genuinely
        unbounded arcs. */
    enum class McfStatus
    {
        OPTIMAL,
        INFEASIBLE,
        UNBOUNDED,
        ITERATION_LIMIT,
        INVALID_INPUT,
        NUMERICAL_ERROR
    };

    /** Convenience ArcInfo/NodeInfo payloads for the common case of a
        Digraph built specifically to be solved as a min-cost-flow
        instance. A graph whose ArcInfo/NodeInfo already models
        something else can still be solved: pass custom accessor
        functors to NetworkSimplex's constructor instead of relying on
        DefaultMcfCost/.../DefaultMcfSupply below. */
    struct McfArcAttributes
    {
        real_t cost = 0.0;
        real_t lower = 0.0;
        real_t capacity = 0.0;
    };

    struct McfNodeAttributes
    {
        real_t supply = 0.0;
    };

    template <class GT>
    struct DefaultMcfCost
    {
        real_t operator()(Arc<GT>* a) const
        {
            return a->get_info().cost;
        }
    };

    template <class GT>
    struct DefaultMcfLower
    {
        real_t operator()(Arc<GT>* a) const
        {
            return a->get_info().lower;
        }
    };

    template <class GT>
    struct DefaultMcfCapacity
    {
        real_t operator()(Arc<GT>* a) const
        {
            return a->get_info().capacity;
        }
    };

    template <class GT>
    struct DefaultMcfSupply
    {
        real_t operator()(Node<GT>* p) const
        {
            return p->get_info().supply;
        }
    };

    /** Primal simplex algorithm specialized to the min-cost-flow network
        structure, a.k.a. the network simplex method (Ahuja, Magnanti &
        Orlin, 1993, ch. 11; Dantzig, 1963, for the general method this
        specializes; Chvátal, 1983, for the classical
        pivoting/degeneracy vocabulary reused throughout this file's doc
        comments; Orlin, 1997, and Ahuja & Orlin, 1992, on how far this
        implementation's O(n)-per-pivot tree update and Bland's rule are
        from the polynomial-time and scaling variants of the literature
        -- deliberately out of scope here, see "Limitations" below).

        ## Model

        min sum_{(i,j) in A} c_ij x_ij
        s.t. sum_out(i) x_ij - sum_in(i) x_ji = b_i, for every node i
             l_ij <= x_ij <= u_ij,                   for every arc (i,j)

        `Cost`/`Lower`/`Capacity` are functors `real_t(Arc<GT>*)`, and
        `Supply` is a functor `real_t(Node<GT>*)` -- the same
        attribute-accessor pattern BellmanFord/Dijkstra/Kruskal already
        use in graphalgorithms.hpp (there called Distance/Cmp/Plus),
        adapted to the four quantities min-cost-flow needs. Unlike those
        classes, this one stores its functors *by value*: DistanceCmp
        (graphalgorithms.hpp) binds Distance/Cmp by reference to a
        constructor default argument, a documented dangling-reference
        hazard the moment the temporary's lifetime doesn't cover the
        whole call chain (see the @warning above DistanceCmp); storing
        by value here avoids that failure mode entirely, at the cost of
        requiring Cost/Lower/Capacity/Supply to be cheaply copyable --
        true of every functor this file's own tests, and the
        McfArcAttributes/McfNodeAttributes-based defaults, use.

        ## Basic feasible solutions

        A basis is a spanning tree T of |V| arcs' worth of connectivity
        (see below); every arc not in T sits at one of its two bounds
        (state AT_LOWER or AT_UPPER). This implementation adds one
        virtual root node (not part of `g`, never exposed in Result) and
        one artificial arc per real node, connecting it to the root, to
        obtain an initial spanning tree/feasible solution without a
        separate phase-I simplex -- the "big-M" construction: artificial
        arcs carry a cost far larger than any real solution could
        (Dantzig, 1963, sec. 4; Ahuja/Magnanti/Orlin, 1993, sec. 11.5).
        If any artificial arc still carries positive flow once no arc
        violates the optimality conditions, the instance is infeasible:
        no combination of real arcs alone could route that node's
        imbalance without artificial help.

        ## Limitations (documented, not silently swallowed)

        - Every arc's capacity must be finite: this implementation does
          not model l_ij <= x_ij with u_ij = +infinity, so UNBOUNDED can
          never actually be produced; INF_CAPACITY below is a large
          finite floating-point bound used internally for artificial
          arcs, not a representation of mathematical infinity.
        - The tree is a plain parent/depth array, walked to its lowest
          common ancestor on every pivot to build the fundamental cycle,
          and rebuilt by a full breadth-first pass over the current
          parent structure after every pivot that changes the basis --
          O(n) per pivot, not the threaded/doubly-linked tree
          representations (with O(1) potential updates) production
          implementations use for large instances (Király & Kovács,
          2012; Ahuja & Orlin, 1992's scaling variant). A deliberate
          scope cut.
        - Only Bland's smallest-index rule is implemented, for both
          entering-arc selection and blocking-arc tie-breaking (Watanabe
          & Watanabe, 2016; Chvátal, 1983, sec. 4.6, on the general LP
          case this specializes). It guarantees finite termination but
          not fast termination; `max_iterations` is a safety net for
          pathological instances, not a claim about worst-case pivot
          counts. */
    template <class GT, class Cost = DefaultMcfCost<GT>,
             class Lower = DefaultMcfLower<GT>,
             class Capacity = DefaultMcfCapacity<GT>,
             class Supply = DefaultMcfSupply<GT>>
    class NetworkSimplex
    {
    public:
        struct Result
        {
            McfStatus status = McfStatus::INVALID_INPUT;
            real_t total_cost = 0.0;
            HashMap<Arc<GT>*, real_t> flow;
            HashMap<Node<GT>*, real_t> potentials;
            HashMap<Arc<GT>*, real_t> reduced_costs;
            nat_t iterations = 0;
            nat_t degenerate_pivots = 0;
            std::string diagnostic;

            bool is_optimal() const
            {
                return status == McfStatus::OPTIMAL;
            }
        };

    private:
        enum class ArcState : uint8_t
        {
            AT_LOWER,
            AT_UPPER,
            BASIC
        };

        Cost cost_of;
        Lower lower_of;
        Capacity capacity_of;
        Supply supply_of;

        static constexpr real_t INF_CAPACITY = 1e18;

        // Every array below is indexed uniformly over arcs [0, m) for
        // real arcs (mirroring g's own arcs, in for_each_arc() order)
        // followed by [m, m + n) for one artificial arc per real node
        // (artificial arc m + k connects node k to the virtual root,
        // whose own node index is n). This lets the pivoting logic
        // (entering-arc scan, cycle construction, flow update) treat
        // both kinds of arc identically; only initial construction and
        // final Result assembly need to know the split.
        nat_t n = 0; // number of real nodes; root's own node index == n
        nat_t m = 0; // number of real arcs
        FixedArray<nat_t> arc_src;
        FixedArray<nat_t> arc_tgt;
        FixedArray<real_t> arc_cost;
        FixedArray<real_t> arc_lower;
        FixedArray<real_t> arc_upper;
        FixedArray<real_t> arc_flow;
        FixedArray<ArcState> arc_state;
        FixedArray<Node<GT>*> node_ptr;     // size n
        FixedArray<Arc<GT>*> real_arc_ptr;  // size m

        FixedArray<nat_t> parent;      // size n + 1 (root at index n)
        FixedArray<nat_t> parent_arc;  // size n + 1
        FixedArray<nat_t> depth;       // size n + 1
        FixedArray<real_t> potential;  // size n + 1
        FixedArray<real_t> node_balance; // size n; original b_i, pre-lower-bound-shift

        real_t eps = 1e-9;
        bool check_invariants_flag = false;

        nat_t total_arcs() const
        {
            return m + n;
        }

        void build_indices(const GT& g)
        {
            n = g.get_num_nodes();
            m = g.get_num_arcs();

            nat_t total = m + n;

            arc_src = FixedArray<nat_t>(total);
            arc_tgt = FixedArray<nat_t>(total);
            arc_cost = FixedArray<real_t>(total);
            arc_lower = FixedArray<real_t>(total);
            arc_upper = FixedArray<real_t>(total);
            arc_flow = FixedArray<real_t>(total);
            arc_state = FixedArray<ArcState>(total);
            node_ptr = FixedArray<Node<GT>*>(n);
            real_arc_ptr = FixedArray<Arc<GT>*>(m);

            parent = FixedArray<nat_t>(n + 1);
            parent_arc = FixedArray<nat_t>(n + 1);
            depth = FixedArray<nat_t>(n + 1);
            potential = FixedArray<real_t>(n + 1);

            nat_t idx = 0;
            g.for_each_node(
                [&](Node<GT>* p)
                {
                    p->cookie_as_int() = (int_t)idx;
                    node_ptr[idx] = p;
                    ++idx;
                });

            idx = 0;
            g.for_each_arc(
                [&](Arc<GT>* a)
                {
                    nat_t s = (nat_t)a->get_src_node()->cookie_as_int();
                    nat_t t = (nat_t)a->get_tgt_node()->cookie_as_int();
                    arc_src[idx] = s;
                    arc_tgt[idx] = t;
                    arc_cost[idx] = cost_of(a);
                    arc_lower[idx] = lower_of(a);
                    arc_upper[idx] = capacity_of(a);
                    arc_flow[idx] = arc_lower[idx];
                    arc_state[idx] = ArcState::AT_LOWER;
                    real_arc_ptr[idx] = a;
                    ++idx;
                });

            g.for_each_node([](Node<GT>* p) { p->cookie_as_int() = 0; });
        }

        // Returns false (INVALID_INPUT) when the instance is
        // structurally invalid; otherwise fills adjusted_balance[k]
        // with b'_k, the balance node k must supply/absorb through arcs
        // *beyond* what every real arc already carries by sitting at
        // its lower bound (see class docs: this is the standard
        // lower-bound-shift used to reduce every arc to [0, u - l]
        // without an extra data structure for it -- arc_flow already
        // *is* x, initialized to l, so no separate x' storage or
        // unshift step is needed anywhere else in this file).
        bool validate(FixedArray<real_t>& adjusted_balance, std::string& why)
        {
            for (nat_t i = 0; i < m; ++i)
            {
                if (arc_lower[i] > arc_upper[i] + eps)
                {
                    why = "arc lower bound exceeds its upper bound";
                    return false;
                }
            }

            adjusted_balance = FixedArray<real_t>(n);
            node_balance = FixedArray<real_t>(n);

            real_t total_supply = 0.0;

            for (nat_t k = 0; k < n; ++k)
            {
                real_t b = supply_of(node_ptr[k]);
                adjusted_balance[k] = b;
                node_balance[k] = b;
                total_supply += b;
            }

            if (std::fabs(total_supply) > eps)
            {
                why = "sum of node supplies/demands is not zero";
                return false;
            }

            for (nat_t i = 0; i < m; ++i)
            {
                adjusted_balance[arc_src[i]] -= arc_lower[i];
                adjusted_balance[arc_tgt[i]] += arc_lower[i];
            }

            return true;
        }

        void build_initial_tree(const FixedArray<real_t>& adjusted_balance,
                                real_t big_m)
        {
            for (nat_t k = 0; k < n; ++k)
            {
                nat_t a = m + k;
                real_t b = adjusted_balance[k];

                if (b >= 0.0)
                {
                    // Node k has net excess supply b: it must send b
                    // units *out* somewhere, so the artificial arc
                    // carries that outflow to the root.
                    arc_src[a] = k;
                    arc_tgt[a] = n; // root
                    arc_flow[a] = b;
                }
                else
                {
                    // Node k has net demand -b: the artificial arc
                    // supplies that deficit as inflow from the root.
                    arc_src[a] = n; // root
                    arc_tgt[a] = k;
                    arc_flow[a] = -b;
                }

                arc_cost[a] = big_m;
                arc_lower[a] = 0.0;
                arc_upper[a] = INF_CAPACITY;
                arc_state[a] = ArcState::BASIC;

                parent[k] = n;
                parent_arc[k] = a;
            }

            parent[n] = n;
            parent_arc[n] = total_arcs(); // sentinel: root has no parent arc

            rebuild_tree_bookkeeping();
        }

        // Recomputes depth[] and potential[] for every node from the
        // current parent[]/parent_arc[] arrays via a breadth-first pass
        // rooted at the virtual root -- O(n) per call. Called after
        // every pivot that changes the tree (not after a bound flip,
        // which changes no tree arc). See class docs "Limitations": a
        // production implementation would update both incrementally in
        // O(1)/O(path length) instead of recomputing from scratch.
        void rebuild_tree_bookkeeping()
        {
            FixedArray<DynArray<nat_t>> children(n + 1);

            for (nat_t v = 0; v < n; ++v)
            {
                children[parent[v]].append(v);
            }

            DynArray<nat_t> queue;
            queue.append(n);
            depth[n] = 0;
            potential[n] = 0.0;

            nat_t head = 0;

            while (head < queue.size())
            {
                assert(queue.size() <= n + 1 && "corrupted tree: BFS revisited a node");
                nat_t u = queue[head++];

                for (nat_t v : children[u])
                {
                    nat_t a = parent_arc[v];
                    depth[v] = depth[u] + 1;

                    // c_uv - pi_u + pi_v == 0 on every tree arc.
                    if (arc_src[a] == u)
                    {
                        potential[v] = potential[u] - arc_cost[a];
                    }
                    else
                    {
                        potential[v] = potential[u] + arc_cost[a];
                    }

                    queue.append(v);
                }
            }
        }

        real_t reduced_cost(nat_t a) const
        {
            return arc_cost[a] - potential[arc_src[a]] + potential[arc_tgt[a]];
        }

        // Bland's rule: the first (smallest-index) nonbasic arc that
        // violates its optimality condition. Returns total_arcs() when
        // none does (the current solution is optimal for the -- possibly
        // big-M-augmented -- problem).
        nat_t find_entering_arc() const
        {
            nat_t total = total_arcs();

            for (nat_t i = 0; i < total; ++i)
            {
                if (arc_state[i] == ArcState::BASIC)
                {
                    continue;
                }

                real_t rc = reduced_cost(i);

                if (arc_state[i] == ArcState::AT_LOWER && rc < -eps)
                {
                    return i;
                }

                if (arc_state[i] == ArcState::AT_UPPER && rc > eps)
                {
                    return i;
                }
            }

            return total;
        }

        struct Candidate
        {
            nat_t arc;
            real_t residual;
            bool forward;
            bool is_entering;
        };

        // One pivot: build the fundamental cycle the entering arc
        // closes, compute theta, update flows, and either flip the
        // entering arc's bound (degenerate w.r.t. the tree) or replace
        // the leaving tree arc with it (re-rooting the subtree that
        // hangs below the leaving arc). Returns the residual (theta) so
        // the caller can count degenerate pivots.
        real_t apply_pivot(nat_t entering)
        {
            bool at_lower = arc_state[entering] == ArcState::AT_LOWER;

            // Effective direction of increase: the arc's own direction
            // if it is leaving its lower bound, reversed if it is
            // leaving its upper bound (decreasing its real flow is the
            // same, cycle-wise, as increasing flow the other way
            // around). See class docs' pivot derivation.
            nat_t s = at_lower ? arc_src[entering] : arc_tgt[entering];
            nat_t t = at_lower ? arc_tgt[entering] : arc_src[entering];

            DynArray<nat_t> s_path_arcs, s_path_nodes;
            DynArray<nat_t> t_path_arcs, t_path_nodes;

            nat_t a = s;
            nat_t b = t;
            nat_t guard = 0;

            while (depth[a] > depth[b])
            {
                assert(++guard <= n + 1 && "corrupted tree: LCA walk (a-side) did not converge");
                s_path_arcs.append(parent_arc[a]);
                s_path_nodes.append(a);
                a = parent[a];
            }

            while (depth[b] > depth[a])
            {
                assert(++guard <= n + 1 && "corrupted tree: LCA walk (b-side) did not converge");
                t_path_arcs.append(parent_arc[b]);
                t_path_nodes.append(b);
                b = parent[b];
            }

            while (a != b)
            {
                assert(++guard <= n + 1 && "corrupted tree: LCA walk (joint) did not converge");
                s_path_arcs.append(parent_arc[a]);
                s_path_nodes.append(a);
                a = parent[a];

                t_path_arcs.append(parent_arc[b]);
                t_path_nodes.append(b);
                b = parent[b];
            }

            DynArray<Candidate> candidates;
            candidates.append(
                {entering, arc_upper[entering] - arc_lower[entering], true,
                 true});

            for (nat_t i = 0; i < s_path_arcs.size(); ++i)
            {
                nat_t arc = s_path_arcs[i];
                nat_t child = s_path_nodes[i];
                bool forward = (arc_src[arc] == parent[child]);
                real_t residual = forward ? (arc_upper[arc] - arc_flow[arc])
                                          : (arc_flow[arc] - arc_lower[arc]);
                candidates.append({arc, residual, forward, false});
            }

            for (nat_t i = 0; i < t_path_arcs.size(); ++i)
            {
                nat_t arc = t_path_arcs[i];
                nat_t child = t_path_nodes[i];
                bool forward = (arc_src[arc] == child);
                real_t residual = forward ? (arc_upper[arc] - arc_flow[arc])
                                          : (arc_flow[arc] - arc_lower[arc]);
                candidates.append({arc, residual, forward, false});
            }

            real_t theta = candidates[0].residual;

            for (nat_t i = 1; i < candidates.size(); ++i)
            {
                theta = std::min(theta, candidates[i].residual);
            }

            if (theta < 0.0)
            {
                theta = 0.0;
            }

            nat_t best = candidates.size();

            for (nat_t i = 0; i < candidates.size(); ++i)
            {
                if (candidates[i].residual > theta + eps)
                {
                    continue;
                }

                if (best == candidates.size() ||
                    candidates[i].arc < candidates[best].arc)
                {
                    best = i;
                }
            }

            arc_flow[entering] += at_lower ? theta : -theta;

            for (nat_t i = 0; i < s_path_arcs.size(); ++i)
            {
                Candidate& c = candidates[1 + i];
                arc_flow[c.arc] += c.forward ? theta : -theta;
            }

            for (nat_t i = 0; i < t_path_arcs.size(); ++i)
            {
                Candidate& c = candidates[1 + s_path_arcs.size() + i];
                arc_flow[c.arc] += c.forward ? theta : -theta;
            }

            const Candidate& leaving = candidates[best];

            if (leaving.is_entering)
            {
                arc_state[entering] =
                    at_lower ? ArcState::AT_UPPER : ArcState::AT_LOWER;
                return theta;
            }

            arc_state[leaving.arc] =
                leaving.forward ? ArcState::AT_UPPER : ArcState::AT_LOWER;
            arc_state[entering] = ArcState::BASIC;

            bool leaving_in_s_path = false;
            nat_t idx_leave = 0;

            for (nat_t i = 0; i < s_path_arcs.size(); ++i)
            {
                if (s_path_arcs[i] == leaving.arc)
                {
                    leaving_in_s_path = true;
                    idx_leave = i;
                    break;
                }
            }

            const DynArray<nat_t>& chain_nodes =
                leaving_in_s_path ? s_path_nodes : t_path_nodes;

            if (!leaving_in_s_path)
            {
                for (nat_t i = 0; i < t_path_arcs.size(); ++i)
                {
                    if (t_path_arcs[i] == leaving.arc)
                    {
                        idx_leave = i;
                        break;
                    }
                }
            }

            nat_t other_endpoint = leaving_in_s_path ? t : s;

            DynArray<nat_t> old_parent_arc_saved;

            for (nat_t i = 0; i <= idx_leave; ++i)
            {
                old_parent_arc_saved.append(parent_arc[chain_nodes[i]]);
            }

            parent[chain_nodes[0]] = other_endpoint;
            parent_arc[chain_nodes[0]] = entering;

            for (nat_t i = 1; i <= idx_leave; ++i)
            {
                parent[chain_nodes[i]] = chain_nodes[i - 1];
                parent_arc[chain_nodes[i]] = old_parent_arc_saved[i - 1];
            }

            rebuild_tree_bookkeeping();

            return theta;
        }

        // Checks, at runtime, every invariant claimed for a basic
        // feasible solution: bounds, arc-state validity, basic-arc
        // count, zero reduced cost on basic arcs, spanning-tree
        // connectivity of the basic arcs (which, combined with the
        // n-edge count on n+1 nodes, rules out cycles too), and flow
        // conservation at every real node.
        bool verify_invariants(std::string& why) const
        {
            nat_t basic_count = 0;
            nat_t total = total_arcs();
            FixedArray<DynArray<nat_t>> adj(n + 1);

            for (nat_t i = 0; i < total; ++i)
            {
                if (arc_flow[i] < arc_lower[i] - 1e-6 ||
                    arc_flow[i] > arc_upper[i] + 1e-6)
                {
                    why = "arc flow out of bounds";
                    return false;
                }

                if (arc_state[i] != ArcState::AT_LOWER &&
                    arc_state[i] != ArcState::AT_UPPER &&
                    arc_state[i] != ArcState::BASIC)
                {
                    why = "arc has no valid state";
                    return false;
                }

                if (arc_state[i] == ArcState::BASIC)
                {
                    ++basic_count;

                    if (std::fabs(reduced_cost(i)) > 1e-4)
                    {
                        why = "basic arc has non-zero reduced cost";
                        return false;
                    }

                    adj[arc_src[i]].append(arc_tgt[i]);
                    adj[arc_tgt[i]].append(arc_src[i]);
                }
            }

            if (basic_count != n)
            {
                why = "basis does not have exactly n tree arcs";
                return false;
            }

            FixedArray<bool> visited(n + 1);

            for (nat_t i = 0; i <= n; ++i)
            {
                visited[i] = false;
            }

            DynArray<nat_t> stack;
            stack.append(n); // root
            visited[n] = true;
            nat_t visited_count = 1;

            while (!stack.is_empty())
            {
                nat_t u = stack.remove_last();

                for (nat_t i = 0; i < adj[u].size(); ++i)
                {
                    nat_t v = adj[u][i];

                    if (!visited[v])
                    {
                        visited[v] = true;
                        ++visited_count;
                        stack.append(v);
                    }
                }
            }

            if (visited_count != n + 1)
            {
                why = "basic arcs do not connect every node to the root";
                return false;
            }

            for (nat_t k = 0; k < n; ++k)
            {
                real_t net = 0.0;

                for (nat_t i = 0; i < total; ++i)
                {
                    if (arc_src[i] == k)
                    {
                        net += arc_flow[i];
                    }

                    if (arc_tgt[i] == k)
                    {
                        net -= arc_flow[i];
                    }
                }

                if (std::fabs(net - node_balance[k]) > 1e-4)
                {
                    why = "flow conservation violated at a node";
                    return false;
                }
            }

            return true;
        }

    public:
        /** Independent optimality certificate for a Result.

            Re-derives, from `g` and the values stored in `r` alone (never
            from the solver's internal pivoting state), the facts that
            together prove `r` optimal by LP duality:
              1. primal feasibility: l <= x <= u on every arc and flow
                 conservation at every node;
              2. complementary slackness with the returned potentials:
                 reduced cost > 0 implies x = l, reduced cost < 0 implies
                 x = u;
              3. strong duality: the primal objective equals the dual
                 objective sum_i b_i pi_i + sum_a (rc_a^+ l_a + rc_a^- u_a),
                 where rc^- = min(rc, 0).
            Because it shares no code with solve()'s pivoting path, a
            true result here is evidence of correctness that does not
            depend on the pivoting logic being right.

            @param g the instance that was solved.
            @param r the result to certify.
            @param why receives the first violated condition, if any.
            @param tol absolute tolerance, scaled by the magnitude of the
                   quantities compared.
            @return true iff `r` is a valid optimality certificate. */
        bool certify(const GT& g, Result& r, std::string& why,
                     real_t tol = 1e-6) const
        {
            if (r.status != McfStatus::OPTIMAL)
            {
                why = "result status is not OPTIMAL";
                return false;
            }

            nat_t nn = g.get_num_nodes();
            FixedArray<Node<GT>*> nodes(nn);
            FixedArray<real_t> net(nn);
            nat_t idx = 0;

            g.for_each_node(
                [&](Node<GT>* p)
                {
                    p->cookie_as_int() = (int_t)idx;
                    nodes[idx] = p;
                    net[idx] = 0.0;
                    ++idx;
                });

            bool ok = true;
            real_t primal = 0.0;
            real_t dual = 0.0;
            real_t scale = 1.0;

            g.for_each_arc(
                [&](Arc<GT>* a)
                {
                    if (!ok)
                    {
                        return;
                    }

                    real_t* fp = r.flow.search(a);

                    if (fp == nullptr)
                    {
                        ok = false;
                        why = "arc missing from the flow map";
                        return;
                    }

                    real_t x = *fp;
                    real_t c = cost_of(a);
                    real_t l = lower_of(a);
                    real_t u = capacity_of(a);
                    nat_t i = (nat_t)a->get_src_node()->cookie_as_int();
                    nat_t j = (nat_t)a->get_tgt_node()->cookie_as_int();

                    real_t* pi = r.potentials.search(nodes[i]);
                    real_t* pj = r.potentials.search(nodes[j]);

                    if (pi == nullptr || pj == nullptr)
                    {
                        ok = false;
                        why = "node missing from the potentials map";
                        return;
                    }

                    scale = std::max(scale, std::max(std::fabs(c * x),
                                                     std::fabs(c * u)));
                    real_t t = tol * std::max(1.0, std::fabs(x));

                    if (x < l - t || x > u + t)
                    {
                        ok = false;
                        why = "primal infeasible: arc flow outside its bounds";
                        return;
                    }

                    real_t rc = c - *pi + *pj;

                    if (rc > tol && std::fabs(x - l) > t)
                    {
                        ok = false;
                        why = "complementary slackness violated: positive "
                              "reduced cost on an arc above its lower bound";
                        return;
                    }

                    if (rc < -tol && std::fabs(x - u) > t)
                    {
                        ok = false;
                        why = "complementary slackness violated: negative "
                              "reduced cost on an arc below its upper bound";
                        return;
                    }

                    net[i] += x;
                    net[j] -= x;
                    primal += c * x;
                    dual += (rc > 0.0) ? rc * l : rc * u;
                });

            if (ok)
            {
                for (nat_t k = 0; k < nn; ++k)
                {
                    real_t b = supply_of(nodes[k]);

                    if (std::fabs(net[k] - b) >
                        tol * std::max(1.0, std::fabs(b)))
                    {
                        ok = false;
                        why = "flow conservation violated at a node";
                        break;
                    }

                    dual += b * *r.potentials.search(nodes[k]);
                }
            }

            g.for_each_node([](Node<GT>* p) { p->cookie_as_int() = 0; });

            if (ok && std::fabs(primal - dual) >
                          tol * 10.0 * std::max(scale, std::fabs(primal)))
            {
                ok = false;
                why = "strong duality violated: primal and dual objectives "
                      "differ";
            }

            return ok;
        }

        NetworkSimplex(Cost c = Cost(), Lower l = Lower(),
                       Capacity cap = Capacity(), Supply s = Supply())
            : cost_of(c), lower_of(l), capacity_of(cap), supply_of(s)
        {
            // empty
        }

        /** Solves the capacitated minimum-cost flow instance described
            by `g` together with this object's Cost/Lower/Capacity/Supply
            functors.

            @param g the instance's directed graph; not modified (this
                   class never adds/removes nodes or arcs on `g` itself,
                   see class docs).
            @param eps_ numerical tolerance used throughout (bound
                   checks, the zero-sum-of-supplies check, degenerate
                   pivot detection, ...).
            @param max_iterations pivot cap; 0 picks an automatic,
                   generous bound. Hitting it reports ITERATION_LIMIT,
                   not a definitive answer about the instance.
            @param big_m the artificial-arc cost; 0 picks an automatic
                   value large enough to dominate any real solution's
                   cost for the given instance (see class docs).
            @param check_invariants when true, every pivot is followed
                   by a consistency check (bounds, basis size, near-zero
                   reduced cost on basic arcs); a violation reports
                   NUMERICAL_ERROR instead of silently continuing. Off
                   by default because of its extra O(n + m) per-pivot
                   cost. */
        typename NetworkSimplex::Result
        solve(const GT& g, real_t eps_ = 1e-9, nat_t max_iterations = 0,
             real_t big_m = 0.0, bool check_invariants = false)
        {
            Result result;

            eps = eps_;
            check_invariants_flag = check_invariants;

            if (!g.is_digraph())
            {
                result.status = McfStatus::INVALID_INPUT;
                result.diagnostic = "graph must be directed";
                return result;
            }

            build_indices(g);

            if (max_iterations == 0)
            {
                max_iterations = 200 * (m + n) + 1000;
            }

            FixedArray<real_t> adjusted_balance;
            std::string why;

            if (!validate(adjusted_balance, why))
            {
                result.status = McfStatus::INVALID_INPUT;
                result.diagnostic = why;
                return result;
            }

            if (n == 0)
            {
                result.status = McfStatus::OPTIMAL;
                return result;
            }

            if (big_m <= 0.0)
            {
                real_t max_abs_cost = 0.0;

                for (nat_t i = 0; i < m; ++i)
                {
                    max_abs_cost = std::max(max_abs_cost, std::fabs(arc_cost[i]));
                }

                big_m = std::max(1e6, (max_abs_cost + 1.0) * (n + 1) * 10.0);
            }

            build_initial_tree(adjusted_balance, big_m);

            while (result.iterations < max_iterations)
            {
                nat_t entering = find_entering_arc();

                if (entering == total_arcs())
                {
                    break;
                }
                real_t theta = apply_pivot(entering);
                ++result.iterations;

                if (theta <= eps)
                {
                    ++result.degenerate_pivots;
                }

                if (check_invariants_flag)
                {
                    std::string invariant_why;

                    if (!verify_invariants(invariant_why))
                    {
                        result.status = McfStatus::NUMERICAL_ERROR;
                        result.diagnostic = invariant_why;
                        return result;
                    }
                }
            }

            if (result.iterations >= max_iterations &&
                find_entering_arc() != total_arcs())
            {
                result.status = McfStatus::ITERATION_LIMIT;
                result.diagnostic = "pivot limit reached before optimality "
                                    "could be established";
                return result;
            }

            for (nat_t k = 0; k < n; ++k)
            {
                if (arc_flow[m + k] > eps)
                {
                    result.status = McfStatus::INFEASIBLE;
                    result.diagnostic =
                        "positive flow remains on an artificial arc: no "
                        "combination of real arcs can satisfy every node's "
                        "supply/demand within its capacities";
                    return result;
                }
            }

            result.status = McfStatus::OPTIMAL;
            result.total_cost = 0.0;

            for (nat_t i = 0; i < m; ++i)
            {
                result.flow.insert(real_arc_ptr[i], arc_flow[i]);
                result.reduced_costs.insert(real_arc_ptr[i], reduced_cost(i));
                result.total_cost += arc_cost[i] * arc_flow[i];
            }

            for (nat_t k = 0; k < n; ++k)
            {
                result.potentials.insert(node_ptr[k], potential[k]);
            }

            return result;
        }
    };

} // end namespace Designar
