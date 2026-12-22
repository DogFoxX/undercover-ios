#pragma once
#include <atomic>
#include <string>

namespace ps {

// Single process-wide log at <root>/log.txt. Safe to call from any thread.
// rotate: the log there becomes <name>.prev.txt and a new one starts (a game
// session); otherwise it carries on (app launch: a crashed session's log stays).
// With the level Off nothing is opened, moved or written: the last log stays.
void LogOpen(const std::string& path, bool rotate = true);
std::string LogPath();

// Log Level (System tab, 0.1.3):
//  Off:    nothing.
//  Normal: what a problem needs and nothing that costs: the app, the game's load and
//          end, settings, the device, heat, crashes, and any line that reports an error
//          (LogLineLevel says which tags).
//  Debug:  every line, and the traces (LogTraces) that otherwise only an environment
//          variable turns on on desktop.
// Normal and crash lines are written at once; Debug lines are gathered and written
// about once a second (LogFlush), so a busy trace doesn't make a write a line.
enum class LogLevel { Off = 0, Normal = 1, Debug = 2 };
// The desktop host's default: every line, traces only by their variables.
void SetLogLevel(LogLevel level, bool traces);
LogLevel GetLogLevel();
// Debug lines are written: check it before work done only to log.
bool LogDebug();
// Debug's traces (the game's every print, file reads, GPU packets...). Inline: hot paths ask.
extern std::atomic<bool> g_logTraces;
inline bool LogTraces() { return g_logTraces.load(std::memory_order_relaxed); }

// A line at the level its tag has (log.cpp, NormalTag: Debug for the busy ones), Normal if it reports an error.
void LogWrite(const char* tag, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
// A line written at Normal whatever its tag (device, heat, the frame rate's caps).
void LogInfo(const char* tag, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
// A line written only at Debug (gathered), whatever its tag.
void LogDebugLine(const char* tag, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
// Writes what is gathered (leaving the foreground, quitting).
void LogFlush();

}  // namespace ps

#define PS_LOG(tag, ...) ::ps::LogWrite(tag, __VA_ARGS__)
#define PS_INFO(tag, ...) ::ps::LogInfo(tag, __VA_ARGS__)
#define PS_DEBUG(tag, ...) ::ps::LogDebugLine(tag, __VA_ARGS__)
