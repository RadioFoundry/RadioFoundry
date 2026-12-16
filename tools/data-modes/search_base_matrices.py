#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Deterministic clean-room search for the RadioFoundry RT-4D QC-LDPC prototypes.

Everything in this file is original code written for this prototype.  No LDPC
tables or third-party implementations are consulted or copied.

The search chooses a small base-matrix support with a chosen column-degree
profile, assigns circulant shifts so that the lifted (Z=32) graph has no
4-cycles, and then hill-climbs the shifts to remove 6-cycles.  A lifted graph
without 4- or 6-cycles has girth at least 8.

Usage:
    python3 search_base_matrices.py --emit-header > qc_ldpc_matrices.h
    python3 search_base_matrices.py --rate 1/2
    python3 search_base_matrices.py --rate 3/4 --seed 7 --info-deg 3 --parity-deg 3

The first command deterministically regenerates the complete
qc_ldpc_matrices.h with the fixed profiles/seeds recorded in HEADER_SPECS.
Single-rate mode prints one matrix table for experimentation.
"""

import argparse
import itertools
import random
import sys

Z = 32


def gf2_rank(rows, ncols):
    """Rank over GF(2) of a list of row bitmasks."""
    basis = {}
    for row in rows:
        x = row
        while x:
            p = x.bit_length() - 1
            if p in basis:
                x ^= basis[p]
            else:
                basis[p] = x
                break
    return len(basis)


def parity_support_invertible(support, mb, kb):
    rows = []
    for r in range(mb):
        mask = 0
        for c in range(mb):
            if support[r][kb + c]:
                mask |= 1 << c
        rows.append(mask)
    return gf2_rank(rows, mb) == mb


def make_support(mb, nb, col_degs, rng):
    """Greedy balanced-row support with exact column degrees."""
    support = [[0] * nb for _ in range(mb)]
    row_load = [0] * mb
    order = list(range(nb))
    rng.shuffle(order)
    for c in order:
        d = col_degs[c]
        # Prefer the least-loaded rows, with random tie-breaking.
        ranked = sorted(range(mb), key=lambda r: (row_load[r], rng.random()))
        chosen = ranked[:d]
        for r in chosen:
            support[r][c] = 1
            row_load[r] += 1
    return support


def enumerate_base_6cycles(support):
    """All simple 6-cycles of the base graph, with the QC signed shift sum.

    Each cycle is returned as six (row, col, sign) entries.  For a lifted
    6-cycle the signed sum of shifts must be 0 modulo Z.
    """
    mb = len(support)
    nb = len(support[0])
    cycles = []
    for a, b, c in itertools.combinations(range(mb), 3):
        for x, y, z in itertools.permutations(range(nb), 3):
            if (support[a][x] and support[b][x] and
                    support[b][y] and support[c][y] and
                    support[c][z] and support[a][z]):
                cycles.append(((a, x, 1), (b, x, -1),
                               (b, y, 1), (c, y, -1),
                               (c, z, 1), (a, z, -1)))
    return cycles


def delta_counts(support, shifts):
    """For each row pair, count how many columns produce each shift delta."""
    mb = len(support)
    nb = len(support[0])
    counts = {}
    owner = {}
    for a in range(mb):
        for b in range(a + 1, mb):
            cnt = {}
            cols = {}
            for c in range(nb):
                if support[a][c] and support[b][c]:
                    d = (shifts[a][c] - shifts[b][c]) % Z
                    cnt[d] = cnt.get(d, 0) + 1
                    cols[c] = d
            counts[(a, b)] = cnt
            owner[(a, b)] = cols
    return counts, owner


def count_4cycles(counts):
    n = 0
    for cnt in counts.values():
        for v in cnt.values():
            if v > 1:
                n += v * (v - 1) // 2
    return n


def greedy_no4_shifts(support, rng, max_restarts=200):
    """Assign shifts column by column so no lifted 4-cycle exists."""
    mb = len(support)
    nb = len(support[0])
    for _ in range(max_restarts):
        shifts = [[-1] * nb for _ in range(mb)]
        used = {}  # row pair -> set of deltas used by earlier columns
        ok = True
        cols = list(range(nb))
        # Dense columns first makes the coloring constraint easier.
        cols.sort(key=lambda c: -sum(support[r][c] for r in range(mb)))
        rng.shuffle(cols)
        # Shuffle again within equal weight groups, deterministically via rng.
        cols.sort(key=lambda c: -sum(support[r][c] for r in range(mb)))
        for c in cols:
            rows = [r for r in range(mb) if support[r][c]]
            rng.shuffle(rows)
            placed = []
            for r in rows:
                candidates = list(range(Z))
                rng.shuffle(candidates)
                found = -1
                for s in candidates:
                    good = True
                    for rp in placed:
                        a, b = (r, rp) if r < rp else (rp, r)
                        if r < rp:
                            d = (s - shifts[rp][c]) % Z
                        else:
                            d = (shifts[rp][c] - s) % Z
                        if d in used.get((a, b), ()):
                            good = False
                            break
                    if good:
                        found = s
                        break
                if found < 0:
                    ok = False
                    break
                shifts[r][c] = found
                for rp in placed:
                    a, b = (r, rp) if r < rp else (rp, r)
                    if r < rp:
                        d = (found - shifts[rp][c]) % Z
                    else:
                        d = (shifts[rp][c] - found) % Z
                    used.setdefault((a, b), set()).add(d)
                placed.append(r)
            if not ok:
                break
        if ok:
            return shifts
    raise RuntimeError("could not find a 4-cycle-free shift assignment")


def optimize_shifts(support, rng, cycles, restarts=8, max_passes=80,
                    kick_rounds=40):
    """Hill-climb shifts to remove all lifted 6-cycles, keeping no 4-cycles."""
    mb = len(support)
    nb = len(support[0])
    positions = [(r, c) for r in range(mb) for c in range(nb)
                 if support[r][c]]
    pos_index = {p: i for i, p in enumerate(positions)}
    inc = [[] for _ in positions]
    for ci, cyc in enumerate(cycles):
        for r, c, sign in cyc:
            inc[pos_index[(r, c)]].append((ci, sign))

    best_global = None
    best_global_zero = None
    for restart in range(restarts):
        shifts = greedy_no4_shifts(support, rng)
        counts, owner = delta_counts(support, shifts)
        if count_4cycles(counts) != 0:
            continue
        residuals = []
        for cyc in cycles:
            val = 0
            for r, c, sign in cyc:
                val += sign * shifts[r][c]
            residuals.append(val % Z)
        zero_count = sum(1 for v in residuals if v == 0)

        def allowed_new_shifts(pi, old_s):
            r, c = positions[pi]
            other_rows = [r2 for r2 in range(mb)
                          if r2 != r and support[r2][c]]
            out = []
            for s in range(Z):
                good = True
                for r2 in other_rows:
                    a, b = (r, r2) if r < r2 else (r2, r)
                    if r < r2:
                        new_d = (s - shifts[r2][c]) % Z
                        old_d = (old_s - shifts[r2][c]) % Z
                    else:
                        new_d = (shifts[r2][c] - s) % Z
                        old_d = (shifts[r2][c] - old_s) % Z
                    cnt = counts[(a, b)]
                    # The old column-c delta is the only allowed match.
                    if cnt.get(new_d, 0) != (1 if new_d == old_d else 0):
                        good = False
                        break
                if good:
                    out.append(s)
            return out

        def apply_move(pi, new_s):
            nonlocal zero_count
            r, c = positions[pi]
            old_s = shifts[r][c]
            if new_s == old_s:
                return
            # Update 4-cycle delta counters.
            for r2 in range(mb):
                if r2 == r or not support[r2][c]:
                    continue
                a, b = (r, r2) if r < r2 else (r2, r)
                if r < r2:
                    old_d = (old_s - shifts[r2][c]) % Z
                    new_d = (new_s - shifts[r2][c]) % Z
                else:
                    old_d = (shifts[r2][c] - old_s) % Z
                    new_d = (shifts[r2][c] - new_s) % Z
                cnt = counts[(a, b)]
                cnt[old_d] -= 1
                if cnt[old_d] == 0:
                    del cnt[old_d]
                cnt[new_d] = cnt.get(new_d, 0) + 1
            # Update 6-cycle residuals.
            delta = (new_s - old_s) % Z
            for ci, sign in inc[pi]:
                old_res = residuals[ci]
                if old_res == 0:
                    zero_count -= 1
                new_res = (old_res + sign * delta) % Z
                residuals[ci] = new_res
                if new_res == 0:
                    zero_count += 1
            shifts[r][c] = new_s

        for p in range(max_passes):
            if zero_count == 0:
                break
            improved = False
            order = list(range(len(positions)))
            rng.shuffle(order)
            for pi in order:
                if zero_count == 0:
                    break
                r, c = positions[pi]
                old_s = shifts[r][c]
                best_s = None
                best_gain = 0
                for s in allowed_new_shifts(pi, old_s):
                    if s == old_s:
                        continue
                    delta = (s - old_s) % Z
                    gain = 0
                    for ci, sign in inc[pi]:
                        old_res = residuals[ci]
                        new_res = (old_res + sign * delta) % Z
                        gain += (1 if new_res == 0 else 0) - (1 if old_res == 0 else 0)
                    if gain < best_gain or (gain == best_gain and gain < 0 and rng.random() < 0.3):
                        if gain < best_gain:
                            best_gain = gain
                            best_s = s
                        elif rng.random() < 0.3:
                            best_s = s
                if best_s is not None and best_gain < 0:
                    apply_move(pi, best_s)
                    improved = True
            if not improved:
                break
        # Keep the best seen from this restart.
        if best_global is None or zero_count < best_global_zero:
            best_global = [row[:] for row in shifts]
            best_global_zero = zero_count
        if best_global_zero == 0:
            break
    return best_global, best_global_zero


def build_target(rate, info_deg, parity_deg):
    if rate == "1/2":
        mb, nb, kb = 8, 16, 8
    else:
        mb, nb, kb = 4, 16, 12
    col_degs = [info_deg] * kb + [parity_deg] * mb
    return mb, nb, kb, col_degs


def search_rate(rate, seed, info_deg, parity_deg, supports, restarts):
    """Deterministic search; returns (stats, support, shifts, result dict)."""
    mb, nb, kb, col_degs = build_target(rate, info_deg, parity_deg)
    rng = random.Random(seed)
    best = None
    for si in range(supports):
        support = None
        for _attempt in range(500):
            candidate = make_support(mb, nb, col_degs, rng)
            if parity_support_invertible(candidate, mb, kb):
                support = candidate
                break
        if support is None:
            raise SystemExit(
                f"rate {rate}: no invertible parity support found for degree "
                f"profile info={info_deg}, parity={parity_deg}")
        cycles = enumerate_base_6cycles(support)
        shifts, zero6 = optimize_shifts(support, rng, cycles, restarts=restarts)
        counts, _ = delta_counts(support, shifts)
        zero4 = count_4cycles(counts)
        row_degs = [sum(support[r]) for r in range(mb)]
        col_degs_actual = [sum(support[r][c] for r in range(mb))
                           for c in range(nb)]
        stats = (zero4, zero6, len(cycles))
        print(f"rate {rate} seed {seed} support {si}: "
              f"4cyc={zero4} 6cyc={zero6} base6={len(cycles)} "
              f"rowdeg={row_degs} coldeg={col_degs_actual}", file=sys.stderr)
        if best is None or stats < best[0]:
            best = (stats, support, shifts, {
                "rate": rate, "seed": seed, "supports": supports,
                "restarts": restarts, "info_deg": info_deg,
                "parity_deg": parity_deg, "mb": mb, "nb": nb, "kb": kb,
                "row_degs": row_degs, "col_degs": col_degs_actual,
                "base6": len(cycles),
            })
        if zero4 == 0 and zero6 == 0:
            break
    (zero4, zero6, _), support, shifts, meta = best
    meta["zero4"] = zero4
    meta["zero6"] = zero6
    print(f"BEST rate {rate}: 4cyc={zero4} 6cyc={zero6}", file=sys.stderr)
    return (zero4, zero6, meta["base6"]), support, shifts, meta


# Fixed profiles/seeds for the checked-in header.  Both rates are regular
# column-weight-3 base matrices: (3,6) for rate 1/2 and (3,12) for rate 3/4.
HEADER_SPECS = {
    "1/2": {"name": "1_2", "seed": 2, "info_deg": 3, "parity_deg": 3,
            "supports": 8, "restarts": 2},
    "3/4": {"name": "3_4", "seed": 1, "info_deg": 3, "parity_deg": 3,
            "supports": 8, "restarts": 2},
}


def format_shift(v):
    return f"{v:2d}" if v >= 0 else "-1"


def emit_header():
    results = {}
    for rate in ("1/2", "3/4"):
        spec = HEADER_SPECS[rate]
        _stats, support, shifts, meta = search_rate(
            rate, spec["seed"], spec["info_deg"], spec["parity_deg"],
            spec["supports"], spec["restarts"])
        results[rate] = (support, shifts, meta)

    print("/*")
    print(" * SPDX-License-Identifier: MIT")
    print(" * qc_ldpc_matrices.h - base matrices generated by search_base_matrices.py")
    print(" *")
    print(" * PROVENANCE: generated by the original deterministic clean-room search")
    print(" * script in this directory.  No standard or third-party LDPC table was")
    print(" * consulted or copied.  Each entry is a cyclic shift in 0..31 or -1 for")
    print(" * a zero ZxZ block, with lifting factor Z=32.  Columns are systematic:")
    print(" * information columns first, parity columns last.")
    print(" *")
    print(" * Regenerate with:")
    print(" *     python3 search_base_matrices.py --emit-header > qc_ldpc_matrices.h")
    print(" */")
    print("#ifndef QC_LDPC_MATRICES_H")
    print("#define QC_LDPC_MATRICES_H")
    print()
    for rate in ("1/2", "3/4"):
        support, shifts, m = results[rate]
        name = HEADER_SPECS[rate]["name"]
        mb, nb, kb = m["mb"], m["nb"], m["kb"]
        girth_text = ("no lifted 4- or 6-cycles (girth >= 8)" if m["zero6"] == 0
                      else f"girth 6 ({m['zero6']} lifted 6-cycles remain)")
        print(f"/* Rate {rate}: {mb}x{nb} base, info columns 0..{kb-1}, "
              f"parity columns {kb}..{nb-1}.")
        print(f" * Row degrees: {m['row_degs']}; column degrees: "
              f"{m['col_degs']}.")
        print(f" * Search: seed={m['seed']}, info_deg={m['info_deg']}, "
              f"parity_deg={m['parity_deg']}, supports={m['supports']}, "
              f"restarts={m['restarts']}.")
        print(f" * Result: lifted 4-cycles={m['zero4']}, {girth_text}; "
              f"parity support is invertible over GF(2). */")
        print(f"static const int8_t qc_ldpc_base_{name}[{mb}][{nb}] = {{")
        for r in range(mb):
            entries = []
            for c in range(nb):
                entries.append(format_shift(shifts[r][c]) if support[r][c] else "-1")
            comma = "," if r + 1 < mb else ""
            print("    { " + ", ".join(entries) + " }" + comma)
        print("};")
        print()
    print("#endif /* QC_LDPC_MATRICES_H */")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emit-header", action="store_true",
                    help="emit complete qc_ldpc_matrices.h using fixed HEADER_SPECS")
    ap.add_argument("--rate", choices=["1/2", "3/4"], default=None)
    ap.add_argument("--seed", type=int, default=None)
    ap.add_argument("--info-deg", type=int, default=3)
    ap.add_argument("--parity-deg", type=int, default=3)
    ap.add_argument("--supports", type=int, default=8)
    ap.add_argument("--restarts", type=int, default=2)
    args = ap.parse_args()

    if args.emit_header:
        emit_header()
        return
    if args.rate is None:
        ap.error("use --emit-header, or --rate 1/2 / --rate 3/4 for a single matrix")
    spec = HEADER_SPECS[args.rate]
    seed = args.seed if args.seed is not None else spec["seed"]
    _stats, support, shifts, meta = search_rate(
        args.rate, seed, args.info_deg, args.parity_deg,
        args.supports, args.restarts)
    for r in range(meta["mb"]):
        print(" ".join(f"{shifts[r][c]:2d}" if support[r][c] else " ."
                       for c in range(meta["nb"])))


if __name__ == "__main__":
    main()
