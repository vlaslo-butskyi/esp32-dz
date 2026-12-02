// Буфер вимірів одного датчика (ДЗ 6.7): масив фіксованого розміру і статистика за вікно звіту.
// Тут немає ESP-IDF і FreeRTOS: пам'ять під масив і захист від гонок дає виклик.
//
// Буфер повний - новий вимір відкидається і рахується в dropped. Масив не росте,
// тому heap не потрібен. Відкинуті виміри видно у звіті.
#ifndef DZ67_SAMPLES_H
#define DZ67_SAMPLES_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  float *data;        // масив на capacity вимірів, його дає виклик (static-масив прошивки)
  uint32_t capacity;
  uint32_t count;     // виміри у вікні, від 0 до capacity
  uint32_t dropped;   // виміри, які не влізли у вікні
} samples_t;

typedef struct {
  uint32_t count;
  uint32_t dropped;
  float avg;          // avg, min, max мають зміст тільки при count > 0
  float min;
  float max;
} samples_stats_t;

void samples_init(samples_t *s, float *storage, uint32_t capacity);

// false - буфер повний, вимір відкинуто і пораховано в dropped.
bool samples_add(samples_t *s, float value);

// Статистика за вікно, потім буфер порожній для наступного вікна.
samples_stats_t samples_take(samples_t *s);

#endif
