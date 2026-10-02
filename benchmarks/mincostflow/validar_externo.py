#!/usr/bin/env python3
"""Validación externa: resuelve cada instancia volcada por
benchmark_mincostflow (--dump) como programa lineal con HiGHS
(scipy.optimize.linprog) y compara el objetivo contra resultados.csv.

Uso: python3 validar_externo.py instancias.txt resultados.csv
Requiere numpy y scipy. Código de salida != 0 si hay discrepancias.
"""
import csv
import sys

import numpy as np
from scipy.optimize import linprog
from scipy.sparse import coo_matrix


def read_instances(path):
    with open(path) as f:
        tokens = f.read().split()
    pos = 0
    while pos < len(tokens):
        iid, n, m = (int(t) for t in tokens[pos:pos + 3])
        pos += 3
        supply = np.array(tokens[pos:pos + n], dtype=float)
        pos += n
        arcs = np.array(tokens[pos:pos + 5 * m], dtype=float).reshape(m, 5)
        pos += 5 * m
        yield iid, n, m, supply, arcs


def solve_lp(n, m, supply, arcs):
    u, v = arcs[:, 0].astype(int), arcs[:, 1].astype(int)
    lower, cap, cost = arcs[:, 2], arcs[:, 3], arcs[:, 4]
    rows = np.concatenate([u, v])
    cols = np.concatenate([np.arange(m), np.arange(m)])
    vals = np.concatenate([np.ones(m), -np.ones(m)])
    a_eq = coo_matrix((vals, (rows, cols)), shape=(n, m)).tocsr()
    return linprog(cost, A_eq=a_eq, b_eq=supply,
                   bounds=list(zip(lower, cap)), method="highs")


def main():
    inst_path, csv_path = sys.argv[1], sys.argv[2]
    with open(csv_path, newline="") as f:
        rows = {int(r["instance_id"]): r for r in csv.DictReader(f)}

    checked = bad = 0
    max_err = 0.0
    for iid, n, m, supply, arcs in read_instances(inst_path):
        row = rows[iid]
        res = solve_lp(n, m, supply, arcs)
        ours_optimal = int(row["status"]) == 0
        ext_optimal = res.status == 0
        checked += 1
        if ours_optimal != ext_optimal:
            bad += 1
            print(f"instancia {iid}: estado distinto (nuestro={row['status']}, HiGHS={res.status})")
            continue
        if ours_optimal:
            err = abs(float(row["objective_value"]) - res.fun)
            max_err = max(max_err, err)
            if err > 1e-5 * max(1.0, abs(res.fun)):
                bad += 1
                print(f"instancia {iid}: objetivo {row['objective_value']} vs HiGHS {res.fun}")
    print(f"{checked} instancias comparadas con HiGHS; discrepancias: {bad}; "
          f"error absoluto máximo: {max_err:.3e}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
