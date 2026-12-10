#!/usr/bin/env python3
"""Pull the restwatch logs off the PS5 over FTP and summarize what happened before a crash.

Usage:
    python pull_restwatch.py 192.168.1.50            # download /data/restwatch from the PS5, then analyze
    python pull_restwatch.py --dir some_folder       # analyze a folder you already copied (USB, any FTP client, ...)

Requires ftpsrv (ps5-payload-dev/ftpsrv) running on the PS5 (port 2121 by default; --port to change). Nothing on the console is changed.
The report is printed and saved as report.txt in the download folder.
"""
import argparse, ftplib, glob, os, re, sys, time

TS = re.compile(r"^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) m=([\d.]+)\] (.*)$")
NSEG = 16


def pull(ip, port, dest):
    os.makedirs(dest, exist_ok=True)
    f = ftplib.FTP()
    f.connect(ip, port, timeout=10)
    # ps5-payload-dev ftpsrv logs in with USER alone; it rejects PASS and NLST, so ask for the known names.
    try:
        f.sendcmd("USER anonymous")
    except ftplib.error_perm:
        pass
    f.sendcmd("TYPE I")
    got = 0
    for i in range(NSEG):
        name = f"restwatch-{i:02d}.log"
        try:
            with open(os.path.join(dest, name), "wb") as out:
                f.retrbinary(f"RETR /data/restwatch/{name}", out.write)
            got += 1
        except ftplib.error_perm:
            os.remove(os.path.join(dest, name))
    f.quit()
    print(f"downloaded {got} segment(s) to {dest}")
    return dest


def load(folder):
    segs = []
    for p in glob.glob(os.path.join(folder, "**", "restwatch-*.log"), recursive=True):
        with open(p, "r", encoding="utf-8", errors="replace") as fh:
            lines = fh.read().split("\n")
        m = re.match(r"#SEG (\d+)", lines[0]) if lines else None
        if m:
            segs.append((int(m.group(1)), p, lines[1:]))
    segs.sort()
    out = []
    for seq, p, lines in segs:
        out.extend((seq, l) for l in lines if l.strip())
    return segs, out


def analyze(folder):
    segs, lines = load(folder)
    rep = []
    P = rep.append
    if not lines:
        return "No restwatch segments found in " + folder
    P(f"{len(segs)} segment(s), {len(lines)} lines, seq {segs[0][0]}..{segs[-1][0]}")
    P(f"first line: {lines[0][1][:100]}")
    P(f"last line:  {lines[-1][1][:100]}")
    runs, cur = [], []
    for seq, l in lines:
        if "## START" in l and cur:
            runs.append(cur)
            cur = []
        cur.append(l)
    runs.append(cur)
    P(f"\n{len(runs)} run(s) of the watchdog (a new run starts every time the payload is started, e.g. after a reboot):")
    for i, run in enumerate(runs):
        stamps = [m for m in (TS.match(l) for l in run) if m]
        first = stamps[0].group(1) if stamps else "?"
        last = stamps[-1].group(1) if stamps else "?"
        gaps = [l for l in run if "## GAP" in l]
        ioerr = [l for l in run if "## IO recovered" in l]
        hbs = [l for l in run if "## HB" in l]
        P(f"  run {i + 1}: {first} -> {last}   heartbeats={len(hbs)}   rest/stall gaps={len(gaps)}   drive-error recoveries={len(ioerr)}")
        for g in gaps[-6:]:
            P("      " + g[:130])
    P("\nOutages between runs (console went away and the watchdog came back later):")
    any_out = False
    for i in range(len(runs) - 1):
        a, b = runs[i], runs[i + 1]
        la = next((TS.match(l) for l in reversed(a) if TS.match(l)), None)
        fb = next((TS.match(l) for l in b if TS.match(l)), None)
        if not (la and fb):
            continue
        any_out = True
        t0 = time.mktime(time.strptime(la.group(1), "%Y-%m-%d %H:%M:%S"))
        t1 = time.mktime(time.strptime(fb.group(1), "%Y-%m-%d %H:%M:%S"))
        tail = a[-40:]
        suspend_hint = any(re.search(r"SuspendSystem|going to suspend|system suspend|S3", l) for l in tail)
        P(f"  run {i + 1} ended {la.group(1)}; run {i + 2} started {fb.group(1)} (silent for {int(t1 - t0)} s)")
        P("   likely state at the end: " + ("it was SUSPENDING/just suspended (look at the lines below)" if suspend_hint else "running normally (no suspend lines in the last 40)"))
        P("   last 25 lines before the silence:")
        for l in a[-25:]:
            P("      " + l[:170])
    if not any_out:
        P("  none: the watchdog ran continuously (no crash or reboot in these logs)")
    return "\n".join(rep)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ip", nargs="?", help="PS5 address (omit with --dir)")
    ap.add_argument("--port", type=int, default=2121, help="ftpsrv port (default 2121)")
    ap.add_argument("--dir", help="analyze this folder instead of downloading")
    a = ap.parse_args()
    if a.dir:
        folder = a.dir
    elif a.ip:
        folder = pull(a.ip, a.port, os.path.join("pulled", time.strftime("%Y%m%d-%H%M%S")))
    else:
        ap.error("give the PS5's IP address, or --dir <folder>")
    text = analyze(folder)
    print(text)
    with open(os.path.join(folder, "report.txt"), "w", encoding="utf-8") as fh:
        fh.write(text + "\n")
    print("\nsaved:", os.path.join(folder, "report.txt"))


if __name__ == "__main__":
    sys.exit(main())
