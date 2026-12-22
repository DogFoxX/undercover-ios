// Network imports. The game runs offline: no link, sockets fail, but WSA
// events behave like real events so network threads block instead of spinning.
#include "objects.h"

using namespace rt;

GUEST_IMPORT(NetDll_WSACreateEvent) { RT_RETURN(NewHandle(NewDispatcher(kNotificationEvent, 0))); }
GUEST_IMPORT(NetDll_WSACloseEvent) { RT_RETURN(CloseHandle(ARG(3)) ? 1 : 0); }
GUEST_IMPORT(NetDll_WSASetEvent) {
  uint32_t o;
  if (!HandleObject(ARG(3), &o)) RT_RETURN(0);
  SetEvent(o);
  RT_RETURN(1);
}
GUEST_IMPORT(NetDll_WSAResetEvent) {
  uint32_t o;
  if (!HandleObject(ARG(3), &o)) RT_RETURN(0);
  ResetEvent(o);
  RT_RETURN(1);
}
GUEST_IMPORT(NetDll_WSAWaitForMultipleEvents) {
  // (count, events*, waitAll, timeoutMs, alertable)
  uint32_t n = ARG(3);
  if (n == 0 || n > 64) RT_RETURN(0xFFFFFFFF);
  uint32_t objs[64];
  for (uint32_t i = 0; i < n; i++)
    if (!HandleObject(Ld32(ARG(4) + i * 4), &objs[i])) RT_RETURN(0xFFFFFFFF);
  bool inf = ARG(6) == 0xFFFFFFFF;
  uint32_t r = WaitObjects(objs, (int)n, ARG(5) != 0, inf, -(int64_t)ARG(6) * 10000);
  RT_RETURN(r == STATUS_TIMEOUT ? 0x102 : r);  // WSA_WAIT_TIMEOUT / WSA_WAIT_EVENT_0 + i
}
GUEST_IMPORT(NetDll_WSAGetLastError) { RT_RETURN(10050); }  // WSAENETDOWN
