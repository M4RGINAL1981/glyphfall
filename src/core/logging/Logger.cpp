// Logger.cpp —thread-safe console/file logger implementation.
#include "core/logging/Logger.hpp"

#include <cstdarg>
#include <chrono>
#include <ctime>
#include <cstdio>

namespace glyphfall::core {

Logger& Logger::Instance() {
  static Logger instance;
  return instance;
}

Logger::~Logger() {
  if (file_ && ownsFile_) {
    std::fclose(file_);
    file_ = nullptr;
  }
}

void Logger::SetFile(const char* path) {
  std::lock_guard lock(mutex_);
  if (file_ && ownsFile_) {
    std::fclose(file_);
    file_ = nullptr;
    ownsFile_ = false;
  }
  if (path && *path) {
    file_ = std::fopen(path, "a");
    ownsFile_ = true;
  }
}

static const char* LevelName(LogLevel level) {
  switch (level) {
    case LogLevel::Trace: return "TRACE";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info:  return "INFO ";
    case LogLevel::Warn:  return "WARN ";
    case LogLevel::Error: return "ERROR";
    default:              return "?????";
  }
}

void Logger::Write(LogLevel level, const char* tag, const char* fmt, ...) {
  if (level < level_ || level == LogLevel::Off) return;

  char timeBuf[16];
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  std::strftime(timeBuf, sizeof(timeBuf), "%H:%M:%S", &tm);

  char msgBuf[2048];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(msgBuf, sizeof(msgBuf), fmt, args);
  va_end(args);

  std::lock_guard lock(mutex_);
  std::FILE* out = file_ ? file_ : stdout;
  std::fprintf(out, "[%s][%s][%-8s] %s\n", timeBuf, tag ? tag : "-", LevelName(level), msgBuf);
  std::fflush(out);
}

} // namespace glyphfall::core
