#include "remote_log.h"

namespace netlog {

static constexpr size_t RING_SZ      = 16 * 1024;
// NB: not LINE_MAX — that's a POSIX <limits.h> macro and collides.
static constexpr size_t LOG_LINE_MAX = 256;

static char     s_ring[RING_SZ];
static size_t   s_ringHead = 0;        // next write index
static bool     s_ringWrap = false;

static char     s_lineBuf[LOG_LINE_MAX];
static size_t   s_lineLen = 0;

static Logger::PublishCb s_pub = nullptr;

Logger LOG;

static void ringWrite(char c) {
  s_ring[s_ringHead++] = c;
  if (s_ringHead == RING_SZ) { s_ringHead = 0; s_ringWrap = true; }
}

static void flushLine() {
  s_lineBuf[s_lineLen] = '\0';
  if (s_pub) s_pub(s_lineBuf, s_lineLen);
  s_lineLen = 0;
}

size_t Logger::write(uint8_t c) {
  Serial.write(c);
  ringWrite((char)c);
  if (c == '\n') {
    flushLine();
  } else if (c != '\r' && s_lineLen < LOG_LINE_MAX - 1) {
    s_lineBuf[s_lineLen++] = (char)c;
  }
  return 1;
}

size_t Logger::write(const uint8_t* buf, size_t n) {
  size_t w = 0;
  for (size_t i = 0; i < n; i++) w += write(buf[i]);
  return w;
}

void Logger::replay(LineCb cb, void* ud) const {
  // Walk the ring oldest → newest and emit each line.
  size_t start = s_ringWrap ? s_ringHead : 0;
  size_t end   = s_ringWrap ? s_ringHead : s_ringHead;
  char   line[LOG_LINE_MAX]; size_t li = 0;
  size_t i = start;
  bool first = true;
  while (first || i != end) {
    first = false;
    char c = s_ring[i];
    if (c == '\n') {
      line[li] = '\0';
      if (li > 0) cb(line, li, ud);
      li = 0;
    } else if (c != '\r' && li < LOG_LINE_MAX - 1) {
      line[li++] = c;
    }
    i = (i + 1) % RING_SZ;
  }
}

void Logger::setPublishCb(PublishCb cb) { s_pub = cb; }

}  // namespace netlog
