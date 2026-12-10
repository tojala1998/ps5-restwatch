/* restwatch: PS5 payload that keeps a crash-survivable log, for catching rest-mode crashes.
 *
 * It records, on the console's own drive (/data/restwatch), with fsync so it survives a panic or a power cut:
 *   - the kernel/system log, read from the local klogsrv stream (127.0.0.1:3232),
 *   - a heartbeat every second, and a GAP line whenever the process was frozen (rest mode) with the length,
 *   - START / klog connect / klog lost / IO error markers.
 * Segments: restwatch-00.log .. restwatch-15.log (8 MB each, oldest overwritten). Each starts with "#SEG <n>".
 * After a crash, re-jailbreak and pull /data/restwatch (see pull_restwatch.py).
 *
 * Writes right after a resume from rest mode were found to be lost (the drive is not ready for ~2-3 s), so all
 * lines go through a RAM buffer: after a resume nothing is written for SETTLE_MS, failed writes are kept and
 * replayed, and I/O errors are logged once the drive answers again.
 *
 * Needs klogsrv running (it is in the usual autoload). Author: Uhnmeyker */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DIR_ "/data/restwatch"
#define PIDF DIR_ "/restwatch.pid"
#define SEG_MAX (8L * 1024 * 1024)
#define NSEG 16
#define FSYNC_MS 250
#define GAP_MS 5000
#define SETTLE_MS 5000

static int segfd = -1;
static long segsize = 0;
static unsigned seq = 0;
static char pend[1 << 18];
static size_t pendlen = 0;
static long hold_until = 0;
static int ioerrs = 0, last_errno = 0;

static long mono_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000L; }

static void stamp(char *out, size_t cap) {
  struct timespec w; clock_gettime(CLOCK_REALTIME, &w);
  struct tm tmv; localtime_r(&w.tv_sec, &tmv);
  long m = mono_ms();
  snprintf(out, cap, "[%04d-%02d-%02d %02d:%02d:%02d m=%ld.%03ld]", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, m / 1000, m % 1000);
}

static void seg_open(void) {
  if (segfd >= 0) { fsync(segfd); close(segfd); }
  seq++;
  char path[96]; snprintf(path, sizeof path, DIR_ "/restwatch-%02u.log", seq % NSEG);
  segfd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0666);
  segsize = 0;
  if (segfd >= 0) {
    char ts[64], l[160]; stamp(ts, sizeof ts);
    int n = snprintf(l, sizeof l, "#SEG %u start %s\n", seq, ts);
    if (write(segfd, l, n) == n) segsize += n;
    fsync(segfd);
  }
}

/* everything goes into RAM first */
static void put(const char *s, size_t n) {
  if (pendlen + n > sizeof pend) {   /* the drive has been unavailable for a long time: drop the oldest half */
    size_t keep = sizeof pend / 2;
    memmove(pend, pend + pendlen - keep, keep); pendlen = keep;
  }
  memcpy(pend + pendlen, s, n); pendlen += n;
}

static void mark(const char *fmt, ...);

/* write the RAM buffer to disk and fsync it; keep it (to be replayed) if anything fails */
static int flush_pending(void) {
  if (pendlen == 0) return 0;
  if (mono_ms() < hold_until) return 0;   /* just resumed: the drive is not ready yet, keep it in RAM */
  if (segfd < 0 || segsize + (long)pendlen > SEG_MAX) seg_open();
  if (segfd < 0) { ioerrs++; last_errno = errno; return -1; }
  ssize_t w = write(segfd, pend, pendlen);
  if (w < 0 || (size_t)w != pendlen) {
    ioerrs++; last_errno = errno;
    if (w > 0) { memmove(pend, pend + w, pendlen - w); pendlen -= w; segsize += w; }
    return -1;
  }
  segsize += w;
  if (fsync(segfd) != 0) { ioerrs++; last_errno = errno; return -1; }   /* not durable: keep the copy, it gets rewritten */
  pendlen = 0;
  if (ioerrs) {
    int e = ioerrs, le = last_errno; ioerrs = 0;
    mark("IO recovered after %d failed write/fsync(s), last errno=%d", e, le);
  }
  return 0;
}

static void mark(const char *fmt, ...) {
  char body[300], ts[64], line[400];
  va_list ap; va_start(ap, fmt); vsnprintf(body, sizeof body, fmt, ap); va_end(ap);
  stamp(ts, sizeof ts);
  int n = snprintf(line, sizeof line, "%s ## %s\n", ts, body);
  put(line, n);
}

/* continue the sequence numbering of whatever is already on disk, so old segments are kept in order */
static void scan_existing(void) {
  for (int i = 0; i < NSEG; i++) {
    char path[96]; snprintf(path, sizeof path, DIR_ "/restwatch-%02d.log", i);
    FILE *f = fopen(path, "r"); if (!f) continue;
    unsigned v = 0; if (fscanf(f, "#SEG %u", &v) == 1 && v > seq) seq = v;
    fclose(f);
  }
}

static int klog_connect(void) {
  int s = socket(AF_INET, SOCK_STREAM, 0); if (s < 0) return -1;
  struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(3232);
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return -1; }
  fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
  return s;
}

int main(void) {
  mkdir(DIR_, 0777);
  FILE *pf = fopen(PIDF, "r");
  if (pf) { int old = 0; if (fscanf(pf, "%d", &old) == 1 && old > 1 && old != getpid()) kill(old, SIGKILL); fclose(pf); }
  pf = fopen(PIDF, "w"); if (pf) { fprintf(pf, "%d", getpid()); fclose(pf); }

  scan_existing();
  seg_open();
  mark("START pid=%d (previous segments kept, next seq %u)", getpid(), seq);
  flush_pending();

  int ks = -1; long next_conn = 0, last_hb = 0, last_sync = mono_ms(), last_loop = mono_ms();
  struct timespec w0; clock_gettime(CLOCK_REALTIME, &w0); long last_wall = w0.tv_sec;
  unsigned long hb = 0; char partial[2048]; size_t plen = 0;

  for (;;) {
    struct pollfd p = { ks, POLLIN, 0 };
    poll(&p, ks >= 0 ? 1 : 0, 250);
    long now = mono_ms(); struct timespec w; clock_gettime(CLOCK_REALTIME, &w);

    /* frozen for a while: the console was in rest mode (or the process was stopped) */
    long dm = now - last_loop, dw = (w.tv_sec - last_wall) * 1000L;
    if (dm > GAP_MS || dw > GAP_MS) {
      hold_until = now + SETTLE_MS;
      mark("GAP mono+%ldms wall+%ldms (frozen: rest mode or stall), resumed; holding disk writes %d ms", dm, dw, SETTLE_MS);
    }
    last_loop = now; last_wall = w.tv_sec;

    if (ks < 0 && now >= next_conn) {
      ks = klog_connect(); next_conn = now + 2000;
      if (ks >= 0) { mark("klog connected (127.0.0.1:3232)"); plen = 0; }
    }
    if (ks >= 0 && (p.revents & (POLLIN | POLLHUP | POLLERR))) {
      char buf[4096]; ssize_t n = read(ks, buf, sizeof buf);
      if (n > 0) {
        for (ssize_t i = 0; i < n; i++) {
          if (buf[i] == '\n' || plen + 1 >= sizeof partial) {
            partial[plen] = 0;
            char ts[64], line[2200]; stamp(ts, sizeof ts);
            int m = snprintf(line, sizeof line, "%s %s\n", ts, partial);
            put(line, m); plen = 0;
          } else if (buf[i] != '\r') partial[plen++] = buf[i];
        }
      } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
        mark("klog stream lost (errno=%d)", errno); close(ks); ks = -1; next_conn = now + 2000;
      }
    }
    if (now - last_hb >= 1000) { last_hb = now; mark("HB %lu", ++hb); }
    if (pendlen && now - last_sync >= FSYNC_MS) { flush_pending(); last_sync = now; }
  }
}
