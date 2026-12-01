#include "schedule.h"

uint32_t schedule_sleep_ms(uint32_t *next_ms, uint32_t now_ms, uint32_t period_ms)
{
  // Різниця зі знаком: > 0 - слот попереду, <= 0 - слот настав або минув.
  int32_t ahead = (int32_t)(*next_ms - now_ms);
  if (ahead > 0) {
    return (uint32_t)ahead;
  }
  uint32_t late = now_ms - *next_ms;
  *next_ms += (late / period_ms + 1) * period_ms;  // перший слот після now_ms
  return *next_ms - now_ms;
}
