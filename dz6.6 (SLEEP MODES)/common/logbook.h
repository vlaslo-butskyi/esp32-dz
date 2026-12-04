// Журнал логера (ДЗ 6.6): лічильник планових перевірок і відліки АЦП.
// Прошивка тримає журнал у RTC-пам'яті (RTC_DATA_ATTR), тому він переживає deep sleep.
// Тут немає ESP-IDF: значення АЦП передає виклик.
//
// Журнал - кільцевий буфер на LOG_CAPACITY відліків. Коли він повний, новий відлік
// переписує найстаріший. Скільки відліків переписано, видно як checks - count.
#ifndef DZ66_LOGBOOK_H
#define DZ66_LOGBOOK_H

#include <stdbool.h>
#include <stdint.h>

#define LOG_CAPACITY UINT16_C(360)  // година відліків з періодом 10 с; тип - як у індексів

#define LOG_ADC_ERROR UINT16_MAX  // відлік, який АЦП не зміг виміряти

typedef struct {
  uint32_t checks;  // планові перевірки з останньої передачі
  uint16_t first;   // індекс найстарішого відліку в mv
  uint16_t count;   // скільки відліків у журналі, від 0 до LOG_CAPACITY
  uint16_t mv[LOG_CAPACITY];
} logbook_t;

void logbook_clear(logbook_t *log);

// false - індекси поза межами масиву (пам'ять RTC пошкоджена). Тоді журнал треба очистити.
bool logbook_valid(const logbook_t *log);

// Одна планова перевірка: checks + 1 і відлік у журнал.
void logbook_add(logbook_t *log, uint16_t mv);

// i-й відлік від найстарішого, i від 0 до count - 1.
uint16_t logbook_at(const logbook_t *log, uint16_t i);

// Сума всіх відліків. База рахує ту саму суму і повертає її в ACK.
uint32_t logbook_sum(const logbook_t *log);

#endif
