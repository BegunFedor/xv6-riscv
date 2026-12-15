#!/usr/bin/env python3
"""Статистика по CSV, собранным collect.py. Печатает результаты и пишет results.txt."""
import csv, math, sys
from collections import Counter

PG = 4096
REG = {"image": ("code", 12), "stack": ("local", 13), "heap": ("brk", 13)}


def load(name):
    with open(f"data/{name}.csv") as f:
        r = csv.DictReader(f)
        return [{k: int(v) for k, v in row.items()} for row in r]


def pages(rows, col):
    return [r[col] // PG for r in rows]


def expected_unique(N, n):
    return N * (1 - (1 - 1 / N) ** n)


def entropy(xs):
    c = Counter(xs)
    n = len(xs)
    return -sum(v / n * math.log2(v / n) for v in c.values())


def pearson(a, b):
    n = len(a)
    ma, mb = sum(a) / n, sum(b) / n
    sa = math.sqrt(sum((x - ma) ** 2 for x in a))
    sb = math.sqrt(sum((x - mb) ** 2 for x in b))
    if sa == 0 or sb == 0:
        return float("nan")
    return sum((x - ma) * (y - mb) for x, y in zip(a, b)) / (sa * sb)


def ranks(a):
    order = sorted(range(len(a)), key=lambda i: a[i])
    r = [0.0] * len(a)
    i = 0
    while i < len(a):
        j = i
        while j + 1 < len(a) and a[order[j + 1]] == a[order[i]]:
            j += 1
        for k in range(i, j + 1):
            r[order[k]] = (i + j) / 2 + 1
        i = j + 1
    return r


def chi2_uniform(xs, lo, N, bins=16):
    """chi^2 для равномерности по bins одинаковым корзинам окна из N позиций."""
    cnt = [0] * bins
    for x in xs:
        cnt[(x - lo) * bins // N] += 1
    e = len(xs) / bins
    return sum((c - e) ** 2 / e for c in cnt)


out = []
def p(*a):
    s = " ".join(str(x) for x in a)
    print(s); out.append(s)

LO = {"code": 256, "local": 6144 + 1, "brk": 14400 + 1}
N = {"code": 4096, "local": 8192, "brk": 8192}
for name in ["baseline", "random", "random1024", "random1024b"]:
    rows = load(name)
    n = len(rows)
    p(f"== {name}: {n} запусков, reloc ok: {sum(r['reloc'] for r in rows)}/{n}")
    for reg, (col, bits) in REG.items():
        xs = pages(rows, col)
        u = len(set(xs))
        line = f"  {reg:5s}: уникальных {u:4d}  энтропия {entropy(xs):5.2f} бит"
        if name != "baseline":
            Nn = N[col]
            line += (f"  ожидается уникальных {expected_unique(Nn, n):7.1f}"
                     f"  chi2(16 корзин,15 ст.св.) {chi2_uniform(xs, LO[col] - (0 if col=='code' else 0) if col!='code' else 256, Nn):6.2f}")
        p(line)
    if name != "baseline":
        cols = ["code", "local", "brk"]
        for i in range(3):
            for j in range(i + 1, 3):
                a = pages(rows, cols[i]); b = pages(rows, cols[j])
                p(f"  Пирсон({cols[i]},{cols[j]}) = {pearson(a, b):+.3f}   "
                  f"Спирмен = {pearson(ranks(a), ranks(b)):+.3f}")
        # порядок областей
        ok = all(r["end"] < r["local"] < r["brk"] < r["heap"] for r in rows)
        p(f"  порядок образ < стек < куча во всех запусках: {ok}")
        # повторения подряд
        rep = sum(1 for a, b in zip(rows, rows[1:]) if a["code"] == b["code"])
        p(f"  совпадений адреса кода у соседних запусков: {rep}")
    p()

# детерминированные режимы
p("== контролируемые режимы (страницы)")
base0 = load("mode0")
for m in (0, 2, 3, 4, 5):
    rows = load(f"mode{m}")
    s = {(r["code"], r["local"], r["brk"]) for r in rows}
    p(f"  режим {m}: разных троек {len(s)} из {len(rows)};"
      f" code={rows[0]['code']:#x} local={rows[0]['local']:#x} brk={rows[0]['brk']:#x}")
d = lambda m, c: load(f"mode{m}")[0][c] - base0[0][c]
p("  сдвиги относительно режима 0 (в страницах):")
for m, nm in ((2, "все"), (3, "образ"), (4, "стек"), (5, "куча")):
    p(f"   режим {m} ({nm}): код {d(m,'code')//PG}, стек {d(m,'local')//PG}, куча {d(m,'brk')//PG}")
p(f"  ожидаемые максимумы: образ {2**12-1}, стек {2**13-1}, куча {2**13-1}")
a, b = open("data/seedA.csv").read(), open("data/seedB.csv").read()
p(f"  одинаковый seed -> одинаковая последовательность: {a == b}")

open("results.txt", "w").write("\n".join(out) + "\n")
