// Logger.hpp —Glyphfall logging facility (thread-safe, printf-style).
#pragma once

#include <cstdio>
#include <mutex>

namespace glyphfall::core {

enum class LogLevel : int { Trace = 0, Debug = 1, Info = 2, Warn = 3, Error = 4, Off = 5 };

class Logger {
public:
  static Logger& Instance();

  void SetLevel(LogLevel level) noexcept { level_ = level; }
  LogLevel GetLevel() const noexcept { return level_; }
  void SetFile(const char* path);

  // tag: subsystem name, fmt: printf-style format.
  void Write(LogLevel level, const char* tag, const char* fmt, ...);

private:
  Logger() = default;
  ~Logger();
  Logger(const Logger&) = delete;
  Logger& operator=(const Logger&) = delete;

  std::mutex mutex_;
  LogLevel level_{LogLevel::Info};
  std::FILE* file_{nullptr};
  bool ownsFile_{false};
};

} // namespace glyphfall::core

#define GF_LOG(level, tag, ...) ::glyphfall::core::Logger::Instance().Write(level, tag, __VA_ARGS__)
#define GF_LOG_TRACE(tag, ...) GF_LOG(::glyphfall::core::LogLevel::Trace, tag, __VA_ARGS__)
#define GF_LOG_DEBUG(tag, ...) GF_LOG(::glyphfall::core::LogLevel::Debug, tag, __VA_ARGS__)
#define GF_LOG_INFO(tag, ...)  GF_LOG(::glyphfall::core::LogLevel::Info, tag, __VA_ARGS__)
#define GF_LOG_WARN(tag, ...)  GF_LOG(::glyphfall::core::LogLevel::Warn, tag, __VA_ARGS__)
#define GF_LOG_ERROR(tag, ...) GF_LOG(::glyphfall::core::LogLevel::Error, tag, __VA_ARGS__)
