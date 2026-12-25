"""Same algorithm on the preceding clip, excluding it from the old gallery."""

import csv
from concurrent.futures import ThreadPoolExecutor
from lab import OUT, cv, np
import panels, recover, score


def run():
    cv.setNumThreads(1)
    # No recoding of frame numbers or look-ahead into this query video.
    for pool in ["C", "AB"]:
        req = list(panels.requests(pool, query="C"))
        with (OUT / f"pairs-{pool}.csv").open("w", newline="") as w, ThreadPoolExecutor(4) as ex:
            writer = csv.writer(w)
            writer.writerow("frame,key,ref,dh,d,p0,p1,turn,n,span,err".split(","))
            writer.writerows(ex.map(lambda r: panels.solve(r, "C"), req))
    recover.run(["C", "AB"], query="C")
    s = score.samples("C-AB", query="C")
    print("C-AB", score.summary(s))
    np.savetxt(
        OUT / "score-C-AB.csv",
        s,
        fmt="%.4f",
        delimiter=",",
        comments="",
        header="frame,bodyX,bodyY,liveX,liveY,direct,pitch,predX,predY,n_direct,n_registered",
    )


if __name__ == "__main__":
    run()
