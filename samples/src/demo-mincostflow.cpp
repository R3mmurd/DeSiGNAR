/*
  This file is part of Designar.

  Author: Alejandro Mujica (aledrums@gmail.com)
*/

#include <iostream>
#include <string>

using namespace std;

#include <graph.hpp>
#include <mincostflow.hpp>

using namespace Designar;

using DGT = Digraph<McfNodeAttributes, McfArcAttributes>;

int main()
{
    // A small transportation instance: two warehouses (W1, W2) with
    // supply, two stores (S1, S2) with demand, and a transshipment hub
    // (H) in between -- the classic textbook shape for a min-cost-flow
    // example (Ahuja, Magnanti & Orlin, 1993, ch. 1).
    DGT g;

    auto w1 = g.insert_node();
    auto w2 = g.insert_node();
    auto hub = g.insert_node();
    auto s1 = g.insert_node();
    auto s2 = g.insert_node();

    w1->get_info().supply = 20;
    w2->get_info().supply = 15;
    hub->get_info().supply = 0;
    s1->get_info().supply = -18;
    s2->get_info().supply = -17;

    auto add_arc = [&](DGT::Node* u, DGT::Node* v, real_t cost, real_t cap)
    {
        auto a = g.insert_arc(u, v);
        a->get_info().cost = cost;
        a->get_info().lower = 0;
        a->get_info().capacity = cap;
        return a;
    };

    add_arc(w1, hub, 2, 100);
    add_arc(w2, hub, 3, 100);
    add_arc(hub, s1, 2, 100);
    add_arc(hub, s2, 2, 100);
    add_arc(w1, s1, 6, 10); // direct shortcuts, more expensive per unit
    add_arc(w2, s2, 5, 10);

    NetworkSimplex<DGT> solver;
    auto result = solver.solve(g, /* eps = */ 1e-9, /* max_iterations = */ 0,
                               /* big_m = */ 0.0, /* check_invariants = */ true);

    cout << "Status: ";

    switch (result.status)
    {
    case McfStatus::OPTIMAL:
        cout << "OPTIMAL\n";
        break;
    case McfStatus::INFEASIBLE:
        cout << "INFEASIBLE\n";
        break;
    default:
        cout << "other (" << (int)result.status << ")\n";
        break;
    }

    if (!result.is_optimal())
    {
        cout << "Diagnostic: " << result.diagnostic << '\n';
        return 1;
    }

    cout << "Total cost: " << result.total_cost << '\n';
    cout << "Pivots: " << result.iterations
        << " (degenerate: " << result.degenerate_pivots << ")\n\n";

    cout << "Flow per arc:\n";

    g.for_each_arc(
        [&](DGT::Arc* a)
        {
            real_t f = *result.flow.search(a);

            if (f > 1e-9)
            {
                cout << "  flow " << f << ", cost/unit "
                    << a->get_info().cost << '\n';
            }
        });

    return 0;
}
