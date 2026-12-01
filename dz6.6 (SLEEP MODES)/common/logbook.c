#include "logbook.h"

void logbook_clear(logbook_t *log)
{
  log->checks = 0;
  log->first  = 0;
  log->count  = 0;
}

bool logbook_valid(const logbook_t *log)
{
  return log->first < LOG_CAPACITY && log->count <= LOG_CAPACITY && log->count <= log->checks;
}

void logbook_add(logbook_t *log, uint16_t mv)
{
  uint16_t slot = (uint16_t)((log->first + log->count) % LOG_CAPACITY);
  log->mv[slot] = mv;
  if (log->count < LOG_CAPACITY) {
    log->count++;
  } else {
    log->first = (uint16_t)((log->first + 1) % LOG_CAPACITY);  // найстаріший переписано
  }
  log->checks++;
}

uint16_t logbook_at(const logbook_t *log, uint16_t i)
{
  return log->mv[(log->first + i) % LOG_CAPACITY];
}

uint32_t logbook_sum(const logbook_t *log)
{
  uint32_t sum = 0;
  for (uint16_t i = 0; i < log->count; i++) {
    sum += logbook_at(log, i);
  }
  return sum;
}
