#pragma once
#include <Arduino.h>

namespace netlog {

class Logger : public Print {
public:
  size_t write(uint8_t c) override;
  size_t write(const uint8_t* buf, size_t n) override;

  // Iterate the ring buffer content as discrete CR/LF-stripped lines,
  // oldest first. Used by mqtt module on (re)connect to replay history.
  using LineCb = void (*)(const char* line, size_t len, void* ud);
  void replay(LineCb cb, void* ud) const;

  // Hook invoked once per complete line (LF terminator stripped).
  // Set by mqtt module to publish to the log topic.
  using PublishCb = void (*)(const char* line, size_t len);
  void setPublishCb(PublishCb cb);
};

extern Logger LOG;

}  // namespace netlog
