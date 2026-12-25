"""Wide-pitch orbit estimates from pairwise rotation and measured turn."""

from grade import *
from rotation import consensus


def tilt(tr, k, h, foc, row=0):
    x, y = tr[k], tr[row]
    z = np.isfinite(x[:, 0] + y[:, 0]) & (np.linalg.norm(x - y, axis=1) > 4)
    if z.sum() < 12:
        return
    pair = consensus(x[z], y[z], 0, foc, foc, True)
    if not pair:
        return
    R, g, err = pair
    sign = np.sign(R[2, 0])
    yaw = sign * np.degrees(np.arccos(np.clip(R[0, 0], -1, 1)))
    if abs(yaw) < 3:
        return
    p1 = np.degrees(np.arctan2(-sign * R[1, 0], sign * R[2, 0]))
    p0 = np.degrees(np.arctan2(sign * R[0, 1], -sign * R[0, 2]))
    span = np.ptp(x[z][g], axis=0)
    return p1, yaw, h, int(g.sum()), err, span[0], p0


def test():
    sensor = np.loadtxt(D / "sensor.csv", delimiter=",", skiprows=1, usecols=range(6))
    table = {int(r[0]): r for r in sensor}
    poses = {int(r["t"]): r for r in read(D / "auto-21.csv")}
    from scipy.optimize import minimize_scalar

    data = []
    for row in read(D / "labels.csv"):
        t = int(row["t"])
        pose = poses[t]
        obs = table[t]
        xyz = obs[1:4] * [1, -1, 1] + [0, 0, 0.6]
        h = obs[5]
        if h < 0 or xyz[0] < 10000:
            continue
        ref = [float(row["x"]), float(row["y"])]
        f = 640 / np.tan(np.deg2rad(37))

        def err(p):
            return np.linalg.norm(projection(xyz, h, p, f) - ref)

        truth = minimize_scalar(err, bounds=(-78, 30), method="bounded").x
        tr = np.load(D / "tracks" / f"N{t:05d}.npz")["tr"]
        votes = []
        for i in range(1, 21):
            H = table[t - i * 6][5]
            diff = (h - H + 180) % 360 - 180
            if not 3 < abs(diff) < 60:
                continue
            r = tilt(tr, i, diff, f)
            if r and abs(r[1] - diff) < 5 and r[3] >= 11 and r[5] > 120 and abs(r[0]) < 78:
                votes.append(r[0])
        p = np.median(votes) if votes else np.nan
        print(
            "%3d %3d %4.1f %4.1f %4.1f %2d %3d %3d"
            % (
                t // 60,
                h,
                truth,
                float(pose["pitch"]),
                p,
                len(votes),
                err(truth),
                float(pose["turn"]) if pose["status"] == "fit" else 0,
            )
        )
        data.append([t, h, truth, float(pose["pitch"]), p, len(votes), err(truth)])
    np.savetxt(D / "turn.csv", data, delimiter=",")


if __name__ == "__main__":
    test()
