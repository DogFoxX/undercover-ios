// Logs fatal faults with the guest address involved, then lets the process die.
#include <atomic>
#include <cstdlib>

#include "files.h"
#include "threads.h"
#include "watch.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

namespace rt {
namespace {
std::atomic<bool> g_reported{false};

void Report(const char* what, uintptr_t fault, uintptr_t pc) {
  // Report only the first fault: later ones are usually caused by the first,
  // or by this handler itself, and would recurse.
  if (g_reported.exchange(true)) return;
  uintptr_t base = (uintptr_t)g_base;
#ifdef _WIN32
  PS_LOG("crash", "host pc = image+%llX", (unsigned long long)(pc - (uintptr_t)GetModuleHandleW(nullptr)));
#endif
  GuestThread* t = CurrentThread();
  if (g_base && fault >= base && fault < base + 0x100000000ull)
    PS_LOG("crash", "%s at guest address %08X (host pc %p, thread %u '%s')", what, (uint32_t)(fault - base), (void*)pc,
           t ? t->id : 0, t ? t->name.c_str() : "host");
  else
    PS_LOG("crash", "%s at host address %p (host pc %p, thread %u '%s')", what, (void*)fault, (void*)pc, t ? t->id : 0,
           t ? t->name.c_str() : "host");
  if (t && t->ctx) {
    PPCContext& c = *t->ctx;
    PS_LOG("crash", "guest lr %08llX r1 %08X r3 %08X r4 %08X r5 %08X r6 %08X r7 %08X r8 %08X r9 %08X r10 %08X r11 %08X "
           "r12 %08X r29 %08X r30 %08X r31 %08X",
           (unsigned long long)c.lr, c.r1.u32, c.r3.u32, c.r4.u32, c.r5.u32, c.r6.u32, c.r7.u32, c.r8.u32, c.r9.u32,
           c.r10.u32, c.r11.u32, c.r12.u32, c.r29.u32, c.r30.u32, c.r31.u32);
    PS_LOG("crash", "guest stack%s", GuestBacktrace(t->ctx).c_str());
    DumpRecentReads();
#ifndef _WIN32
    // Physical memory views are always mapped, so they are safe to read here.
    for (uint32_t a : {c.r3.u32, c.r30.u32 - 4})
      if (a >= 0xA0000000u)
        PS_LOG("crash", "%08X: %08X %08X %08X %08X %08X %08X %08X %08X", a, Ld32(a), Ld32(a + 4), Ld32(a + 8),
               Ld32(a + 12), Ld32(a + 16), Ld32(a + 20), Ld32(a + 24), Ld32(a + 28));
#endif
#ifdef _WIN32
    uint32_t regs[] = {c.r3.u32, c.r4.u32 - 16, c.r31.u32, c.r30.u32};
    for (uint32_t a : regs) {
      MEMORY_BASIC_INFORMATION mbi;
      if (!g_base || !VirtualQuery(g_base + a, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) continue;
      char line[200];
      int n = snprintf(line, sizeof line, "%08X:", a);
      for (int i = 0; i < 8; i++) n += snprintf(line + n, sizeof line - n, " %08X", Ld32(a + i * 4));
      PS_LOG("crash", "%s", line);
    }
#endif
  }
}

#ifdef _WIN32
LONG CALLBACK Handler(EXCEPTION_POINTERS* ep) {
  auto* r = ep->ExceptionRecord;
  if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
    Report(r->ExceptionInformation[0] ? "write fault" : "read fault", (uintptr_t)r->ExceptionInformation[1],
           (uintptr_t)r->ExceptionAddress);
  } else if (r->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION || r->ExceptionCode == EXCEPTION_STACK_OVERFLOW ||
             r->ExceptionCode == EXCEPTION_INT_DIVIDE_BY_ZERO) {
    Report("exception", (uintptr_t)r->ExceptionCode, (uintptr_t)r->ExceptionAddress);
  }
  return EXCEPTION_CONTINUE_SEARCH;  // let a debugger or the OS handle it
}
#else
void Handler(int sig, siginfo_t* info, void* uctx) {
  // A write to a page the write watch made read-only: opened again, retried.
  if ((sig == SIGBUS || sig == SIGSEGV) && WatchFault((uintptr_t)info->si_addr)) return;
  uintptr_t pc = 0;
#if defined(__APPLE__) && defined(__aarch64__)
  pc = (uintptr_t)((ucontext_t*)uctx)->uc_mcontext->__ss.__pc;
#endif
  Report(sig == SIGBUS ? "bus error" : sig == SIGILL ? "illegal instruction" : "segfault", (uintptr_t)info->si_addr, pc);
  signal(sig, SIG_DFL);
  raise(sig);
}
#endif
}  // namespace

void InstallCrashHandler() {
  static bool done = false;
  if (done) return;
  done = true;
#ifdef _WIN32
  AddVectoredExceptionHandler(1, Handler);
#else
  struct sigaction sa {};
  sa.sa_sigaction = Handler;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);
  sigaction(SIGILL, &sa, nullptr);
#endif
}

}  // namespace rt
