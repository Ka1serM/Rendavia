import math
import numpy as np


def resample(loop, step):
    p = np.array(loop + [loop[0]], float)
    seg = np.hypot(*np.diff(p, axis=0).T)
    s = np.concatenate([[0], np.cumsum(seg)])
    n = max(int(s[-1] / step), 12)
    t = np.linspace(0, s[-1], n, endpoint=False)
    return np.stack([np.interp(t, s, p[:, 0]), np.interp(t, s, p[:, 1])], 1)


def corners(p, window, min_turn):
    n = len(p)
    turn = np.zeros(n)
    for i in range(n):
        a = p[i] - p[i - window]
        b = p[(i + window) % n] - p[i]
        turn[i] = abs(math.degrees(math.atan2(a[0] * b[1] - a[1] * b[0], a @ b)))
    out = [i for i in range(n) if turn[i] > min_turn and turn[i] >= turn[i - 1] and turn[i] >= turn[(i + 1) % n]]
    return out


def unit(v):
    return v / (np.linalg.norm(v) or 1.0)


def bez(c, t):
    t = t[:, None]
    u = 1 - t
    return u ** 3 * c[0] + 3 * u * u * t * c[1] + 3 * u * t * t * c[2] + t ** 3 * c[3]


def bez_d(c, t, order):
    t = t[:, None]
    u = 1 - t
    if order == 1:
        return 3 * (u * u * (c[1] - c[0]) + 2 * u * t * (c[2] - c[1]) + t * t * (c[3] - c[2]))
    return 6 * (u * (c[2] - 2 * c[1] + c[0]) + t * (c[3] - 2 * c[2] + c[1]))


def fit_one(p, u, t1, t2):
    a1 = np.outer(3 * (1 - u) ** 2 * u, t1)
    a2 = np.outer(3 * (1 - u) * u ** 2, t2)
    c11, c12, c22 = (a1 * a1).sum(), (a1 * a2).sum(), (a2 * a2).sum()
    base = bez(np.array([p[0], p[0], p[-1], p[-1]]), u)
    tmp = p - base
    x1, x2 = (a1 * tmp).sum(), (a2 * tmp).sum()
    det = c11 * c22 - c12 * c12
    seg = np.linalg.norm(p[-1] - p[0])
    if abs(det) > 1e-12:
        al1, al2 = (x1 * c22 - x2 * c12) / det, (c11 * x2 - c12 * x1) / det
    else:
        al1 = al2 = seg / 3
    if al1 < 1e-6 * seg or al2 < 1e-6 * seg:
        al1 = al2 = seg / 3
    return np.array([p[0], p[0] + t1 * al1, p[-1] + t2 * al2, p[-1]])


def reparam(c, p, u):
    d = bez(c, u) - p
    d1, d2 = bez_d(c, u, 1), bez_d(c, u, 2)
    num = (d * d1).sum(1)
    den = (d1 * d1).sum(1) + (d * d2).sum(1)
    with np.errstate(divide="ignore", invalid="ignore"):
        nu = np.where(np.abs(den) > 1e-12, u - num / den, u)
    return np.clip(nu, 0, 1)


def fit(p, t1, t2, tol):
    if len(p) == 2:
        d = np.linalg.norm(p[1] - p[0]) / 3
        return [np.array([p[0], p[0] + t1 * d, p[1] + t2 * d, p[1]])]
    s = np.concatenate([[0], np.cumsum(np.hypot(*np.diff(p, axis=0).T))])
    u = s / s[-1]
    for _ in range(12):
        c = fit_one(p, u, t1, t2)
        err = np.hypot(*(bez(c, u) - p).T)
        if err.max() <= tol:
            return [c]
        u = reparam(c, p, u)
    i = int(np.clip(np.argmax(err), 1, len(p) - 2))
    tc = unit(p[i - 1] - p[i + 1])
    return fit(p[:i + 1], t1, tc, tol) + fit(p[i:], -tc, t2, tol)


def fit_loop(loop, tol=0.03, step=0.03, corner_window=6, corner_turn=55.0):
    p = resample(loop, step)
    n = len(p)
    cs = corners(p, corner_window, corner_turn)
    if not cs:
        cs_smooth = [0, n // 2]
        segs = []
        for a, b in zip(cs_smooth, cs_smooth[1:] + [cs_smooth[0] + n]):
            idx = [k % n for k in range(a, b + 1)]
            pa, pb = p[idx[0]], p[idx[-1]]
            t1 = unit(p[(idx[0] + 1) % n] - p[idx[0] - 1])
            t2 = unit(p[idx[-1] - 1] - p[(idx[-1] + 1) % n])
            segs += fit(p[idx], t1, t2, tol)
        return segs
    segs = []
    k = 3
    for a, b in zip(cs, cs[1:] + [cs[0] + n]):
        idx = [j % n for j in range(a, b + 1)]
        q = p[idx]
        t1 = unit(q[min(k, len(q) - 1)] - q[0])
        t2 = unit(q[max(len(q) - 1 - k, 0)] - q[-1])
        segs += fit(q, t1, t2, tol)
    return segs


def num(v, nd=2):
    s = f"{v:.{nd}f}".rstrip("0").rstrip(".")
    return "0" if s in ("", "-0") else s


def path_d(segs, nd=2):
    f = lambda v: num(v, nd)
    out = [f"M{f(segs[0][0][0])} {f(segs[0][0][1])}"]
    for c in segs:
        out.append("C" + " ".join(f"{f(x)} {f(y)}" for x, y in c[1:]))
    return "".join(out) + "Z"


def max_error(segs, loop):
    curve = np.concatenate([bez(c, np.linspace(0, 1, 1500)) for c in segs])
    pts = np.array(loop)
    return max(float(np.min(np.hypot(curve[:, 0] - x, curve[:, 1] - y))) for x, y in pts[::2])


if __name__ == "__main__":
    import json, sys
    data = json.load(open(sys.argv[1]))
    for part in ("body", "dot"):
        for loop in data[part]["loops"]:
            segs = fit_loop(loop)
            print(part, len(loop), "points ->", len(segs), "curves, max error", round(max_error(segs, loop), 3), "px")
