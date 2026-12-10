# restwatch

A PS5 payload that keeps a **crash-survivable log** so you can find out what happened when a jailbroken PS5
hangs or panics around rest mode, even if your PC was off at the time. Everything is stored on the console's own
drive and synced to disk, so after a crash you re-jailbreak, pull the files and read them.

## Requirements (both must be running on the PS5)

| Payload | Why |
|---|---|
| **[klogsrv](https://github.com/ps5-payload-dev/klogsrv)** | restwatch reads the system log from klogsrv's local stream (`127.0.0.1:3232`). A second reader of `/dev/klog` is not possible, so without klogsrv it only logs its own heartbeat. |
| **[ftpsrv](https://github.com/ps5-payload-dev/ftpsrv)** | `tools/pull_restwatch.py` downloads the logs from the console over FTP (port 2121). You can also copy `/data/restwatch` off by any other means and use `--dir`. |

Plus Python 3 on your PC for the pull tool (standard library only).

## What it records

In `/data/restwatch/`, as `restwatch-00.log` .. `restwatch-15.log` (8 MB each, oldest overwritten, so about
128 MB at most). Each file starts with `#SEG <n>`, and every line carries a wall-clock time and a monotonic
time:

- the **system log** (klogsrv stream), including the suspend sequence;
- a **heartbeat** every second;
- a **GAP** line whenever the process was frozen (rest mode), with how long;
- **START**, **klog connected / lost** and **IO recovered** markers.

It syncs to disk about every 250 ms, so a panic or a power cut costs at most the last moments.

## Setup

1. Start `klogsrv` and `ftpsrv`.
2. Send `restwatch.elf` to your payload loader, or add it to Payload Manager autoload **after klogsrv**
   (it retries the klog connection, so the order is not critical). A newer copy replaces an older running one.
3. Use the console normally. Leave it in rest mode overnight if that is when it crashes.

## After a crash

1. Re-jailbreak and start `ftpsrv`.
2. On your PC: `python tools/pull_restwatch.py <PS5 IP>`

It downloads the segments, merges them in order and prints a report (also saved as `report.txt`): each run of
the watchdog, every rest/stall gap, how long the console was silent between runs, and the **last 25 lines
before the silence**, with a hint whether it was suspending. `--dir <folder>` analyzes files you copied yourself.

## Good to know

- **There is no log while the console is fully suspended**: the CPU is off. restwatch captures everything up
  to the suspend and from the first instant after resume.
- Right after a resume from rest mode the console's drive returns I/O errors (errno 5) for a few seconds. restwatch
  keeps new lines in RAM, waits 5 seconds after a gap, then writes and replays them, and logs
  `IO recovered after N failed write/fsync(s)`.
- klogsrv drops its connection at suspend and comes back several seconds after resume, so kernel messages from
  the first seconds after resume may be missing. The heartbeat, GAP and drive-error markers are still there.
- It writes roughly 100-150 MB per day of normal use (the system log is chatty) with frequent syncs. Stop it when
  you are not hunting a problem if that worries you.

## Build

Needs the [ps5-payload-sdk](https://github.com/ps5-payload-dev/pacbrew-repo):

    make PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk

Author: Uhnmeyker
