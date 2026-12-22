#include "posix_compat.h"
#include "log.h"

#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>

namespace ps {

std::atomic<bool> g_logTraces{false};

namespace {
std::mutex g_mu;
std::condition_variable g_cv;
FILE* g_file = nullptr;
std::string g_path;
std::string g_pending;         // Debug lines not written yet
uint64_t g_written = 0;        // bytes in this log
bool g_full = false;           // past kDebugCap: Debug lines dropped
bool g_flusher = false;        // its thread started
std::atomic<int> g_level{int(LogLevel::Debug)};

constexpr size_t kPendingMax = 64 * 1024;            // written then, whatever the time
constexpr uint64_t kDebugCap = 256ull * 1024 * 1024;  // a log with traces stops growing here (Normal lines go on)

// The tags written at Normal. Every other tag (audio, file, gpu, metal, perf, thread,
// xam, stub, rt, input, touch, ...) is written each second, a file opened or a thread
// made: Debug only, unless the line reports an error.
bool NormalTag(const char* tag) {
  static const char* const kNormal[] = {"app",  "game", "launcher", "crash", "iso",   "tu",  "dlc",
                                        "mods", "cheats", "profile", "pause", "heap", "gyro"};
  for (const char* t : kNormal)
    if (!strcmp(tag, t)) return true;
  return false;
}

bool ReportsError(const char* msg) {
  for (const char* p = msg; *p; p++) {
    const char c = char(tolower((unsigned char)*p));
    if (c == 'e' && !strncasecmp(p, "error", 5)) return true;
    if (c == 'f' && (!strncasecmp(p, "fail", 4) || !strncasecmp(p, "fatal", 5))) return true;
  }
  return false;
}

// (g_mu held)
void WritePending() {
  if (g_pending.empty()) return;
  if (g_file) {
    fwrite(g_pending.data(), 1, g_pending.size(), g_file);
    fflush(g_file);
  }
  g_pending.clear();
}

void Flusher() {
  std::unique_lock<std::mutex> l(g_mu);
  for (;;) {
    g_cv.wait_for(l, std::chrono::seconds(1));
    WritePending();
  }
}

void Emit(const char* tag, bool normal, const char* msg) {
  auto now = std::chrono::system_clock::now();
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
  std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
  localtime_r(&t, &tm);
  char ts[32];
  strftime(ts, sizeof ts, "%H:%M:%S", &tm);
  char line[2200];
  int n = snprintf(line, sizeof line, "%s.%03lld [%s] %s\n", ts, (long long)ms, tag, msg);
  if (n < 0) return;
  if (n >= int(sizeof line)) n = int(sizeof line) - 1;

  std::lock_guard<std::mutex> l(g_mu);
  if (!g_file && g_path.empty()) {  // (not opened yet: the desktop's first lines)
    fwrite(line, 1, size_t(n), stderr);
    return;
  }
  if (!normal) {
    if (g_full) return;
    if (g_written + g_pending.size() > kDebugCap) {
      g_full = true;
      static const char kNote[] = "[log] the log reached 256 MiB: Debug lines left out from here on\n";
      g_pending.append(kNote, sizeof kNote - 1);
      WritePending();
      return;
    }
    g_pending.append(line, size_t(n));
    g_written += size_t(n);
    if (g_pending.size() >= kPendingMax) WritePending();
    if (!g_flusher) {
      g_flusher = true;
      std::thread(Flusher).detach();
    }
    return;
  }
  // A Normal line goes out at once, with the Debug lines before it (in order).
  g_pending.append(line, size_t(n));
  g_written += size_t(n);
  WritePending();
}
}  // namespace

void SetLogLevel(LogLevel level, bool traces) {
  g_level = int(level);
  g_logTraces = traces && level == LogLevel::Debug;
  std::lock_guard<std::mutex> l(g_mu);
  if (level == LogLevel::Off) {
    WritePending();
    if (g_file) fclose(g_file);
    g_file = nullptr;
  } else if (!g_file && !g_path.empty()) {
    g_file = fopen(g_path.c_str(), "a");  // (turned on with the app running: carries on)
  }
}

LogLevel GetLogLevel() { return LogLevel(g_level.load(std::memory_order_relaxed)); }
bool LogDebug() { return g_level.load(std::memory_order_relaxed) >= int(LogLevel::Debug); }

void LogOpen(const std::string& path, bool rotate) {
  std::lock_guard<std::mutex> l(g_mu);
  WritePending();
  if (g_file) fclose(g_file);
  g_file = nullptr;
  g_path = path;
  g_written = 0;
  g_full = false;
  if (g_level.load() == int(LogLevel::Off)) return;  // (the last log stays as it was)
  if (rotate) {
    std::string prev = path;
    size_t dot = prev.rfind(".txt");
    prev = dot != std::string::npos && dot == prev.size() - 4 ? prev.substr(0, dot) + ".prev.txt" : prev + ".prev";
    std::remove(prev.c_str());
    std::rename(path.c_str(), prev.c_str());  // (nothing there yet: fails, fine)
  }
  g_file = fopen(path.c_str(), rotate ? "w" : "a");
}

std::string LogPath() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_path;
}

void LogFlush() {
  std::lock_guard<std::mutex> l(g_mu);
  WritePending();
}

void LogWrite(const char* tag, const char* fmt, ...) {
  const int level = g_level.load(std::memory_order_relaxed);
  if (level == int(LogLevel::Off)) return;
  char msg[2048];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  const bool normal = NormalTag(tag) || ReportsError(msg);
  if (!normal && level < int(LogLevel::Debug)) return;
  Emit(tag, normal, msg);
}

void LogInfo(const char* tag, const char* fmt, ...) {
  if (g_level.load(std::memory_order_relaxed) == int(LogLevel::Off)) return;
  char msg[2048];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  Emit(tag, true, msg);
}

void LogDebugLine(const char* tag, const char* fmt, ...) {
  if (g_level.load(std::memory_order_relaxed) < int(LogLevel::Debug)) return;
  char msg[2048];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  Emit(tag, false, msg);
}

}  // namespace ps
