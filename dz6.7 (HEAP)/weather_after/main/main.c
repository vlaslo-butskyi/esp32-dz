// ДЗ 6.7 - метеостанція після рефакторингу.
//
// Поведінка як у вихідному коді: два «датчики» (температура раз на 100 мс, вологість раз на 50 мс,
// вологість іноді «зависає» на 3 с) складають виміри у свої буфери, задача звіту раз на 2 с друкує
// середнє, мінімум і максимум і очищає буфери.
//
// Що змінилося:
//   - після старту немає жодного malloc / realloc / free: буфери вимірів - static-масиви
//     фіксованого розміру, повний буфер відкидає новий вимір і рахує його в drop;
//   - буфер кожного датчика захищає свій м'ютекс: продюсер і звіт працюють на різних ядрах;
//   - задачі і м'ютекси створено статично (xTaskCreateStatic, xSemaphoreCreateMutexStatic);
//   - стеки підібрано за uxTaskGetStackHighWaterMark, звіт друкує HWM кожної задачі;
//   - звіт друкує free heap і мінімальний free heap за весь час роботи;
//   - час - у мс через pdMS_TO_TICKS, період - vTaskDelayUntil.
// Буфер і статистика - у ../../common/samples.c, з тестами на ПК.

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "samples.h"

#define TEMP_PERIOD_MS     UINT32_C(100)
#define HUM_PERIOD_MS      UINT32_C(50)
#define REPORT_PERIOD_MS   UINT32_C(2000)
#define HANG_MS            UINT32_C(3000)  // датчик «завис»; зависає тільки вологість
#define HUM_HANG_CHANCE    UINT32_C(50)    // у середньому один вимір з 50
#define NO_HANG            UINT32_C(0)

// Симуляція як у вихідному коді: крок 0,1, температура 20,0..29,9, вологість 40,0..69,9.
#define VALUE_STEP         0.1f
#define TENTHS_PER_UNIT    INT32_C(10)     // звіт друкує одну цифру після крапки
#define TEMP_MIN           20.0f
#define TEMP_STEPS         UINT32_C(100)
#define HUM_MIN            40.0f
#define HUM_STEPS          UINT32_C(300)

// Буфер на два вікна звіту: за вікно приходить 2000 / період вимірів.
// Запас потрібен, якщо звіт запізнився (наприклад, друк зайняв більше часу).
#define WINDOWS_IN_BUFFER  UINT32_C(2)
#define TEMP_CAPACITY      (WINDOWS_IN_BUFFER * REPORT_PERIOD_MS / TEMP_PERIOD_MS)
#define HUM_CAPACITY       (WINDOWS_IN_BUFFER * REPORT_PERIOD_MS / HUM_PERIOD_MS)

// Стеки підібрано за High Water Mark (README): зі стеком 4096 Б датчик використав 728 Б,
// звіт - 1976 Б у нативній збірці (newlib) і менше у PlatformIO (picolibc).
// Розмір - використане у гіршій збірці + запас не менше 25 %, округлено вгору до 512 Б.
// В ESP-IDF розмір стеку - у байтах (StackType_t = uint8_t), у ванільному FreeRTOS - у словах.
#define SENSOR_STACK_BYTES UINT32_C(1024)
#define REPORT_STACK_BYTES UINT32_C(3072)

// Звіт нижче за датчики: друк у UART займає мілісекунди і не має затримувати вимір.
#define SENSOR_PRIO        ((UBaseType_t)6)
#define REPORT_PRIO        ((UBaseType_t)5)

static_assert(sizeof(StackType_t) == 1U, "ESP-IDF: розмір стеку в байтах");

typedef struct {
  const char *name;
  uint32_t period_ms;
  float min_value;
  uint32_t steps;
  uint32_t hang_chance;  // NO_HANG - датчик не зависає
  samples_t samples;     // спільні дані продюсера і звіту, тільки під lock
  SemaphoreHandle_t lock;
  StaticSemaphore_t lock_buf;
  TaskHandle_t task;
  StaticTask_t task_buf;
  StackType_t stack[SENSOR_STACK_BYTES];
} sensor_t;

static float s_temp_data[TEMP_CAPACITY];
static float s_hum_data[HUM_CAPACITY];

static sensor_t s_temp = {
    .name = "temperature",
    .period_ms = TEMP_PERIOD_MS,
    .min_value = TEMP_MIN,
    .steps = TEMP_STEPS,
    .hang_chance = NO_HANG,
};

static sensor_t s_hum = {
    .name = "humidity",
    .period_ms = HUM_PERIOD_MS,
    .min_value = HUM_MIN,
    .steps = HUM_STEPS,
    .hang_chance = HUM_HANG_CHANCE,
};

static StaticTask_t s_report_buf;
static StackType_t s_report_stack[REPORT_STACK_BYTES];

static void sensor_task(void *arg)
{
  sensor_t *s = arg;
  TickType_t last_wake = xTaskGetTickCount();
  for (;;) {
    const float value = s->min_value + (float)(esp_random() % s->steps) * VALUE_STEP;

    xSemaphoreTake(s->lock, portMAX_DELAY);
    (void)samples_add(&s->samples, value);  // повний буфер: вимір пораховано в dropped
    xSemaphoreGive(s->lock);

    if ((s->hang_chance != NO_HANG) && ((esp_random() % s->hang_chance) == 0U)) {
      vTaskDelay(pdMS_TO_TICKS(HANG_MS));
      // Без цього рядка vTaskDelayUntil віддав би 60 пропущених періодів підряд.
      last_wake = xTaskGetTickCount();
    }
    vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(s->period_ms));
  }
}

// Статистика за вікно і очищення - одна дія під м'ютексом: жоден вимір не загубиться між ними.
static samples_stats_t sensor_take(sensor_t *s)
{
  xSemaphoreTake(s->lock, portMAX_DELAY);
  const samples_stats_t st = samples_take(&s->samples);
  xSemaphoreGive(s->lock);
  return st;
}

// Число з однією цифрою після крапки, без "%f". printf("%f") у newlib (нативна збірка, ESP-IDF 5.5)
// виділяє з heap буфери перетворення, коли вперше бачить число нового розміру, і тримає їх
// у стані libc задачі для наступних викликів. Кеш має межу, але heap після старту змінюється:
// плата показала -64 Б на 7-му звіті. Ціле число друкується без heap.
// lroundf() округлює 0,05 від нуля, тому середнє 25,25 дає 25,3.
static void print_tenths(const char *label, float value)
{
  int32_t tenths = (int32_t)lroundf(value * (float)TENTHS_PER_UNIT);
  const char *sign = "";
  if (tenths < 0) {
    sign = "-";
    tenths = -tenths;
  }
  printf(" %s=%s%" PRId32 ".%" PRId32, label, sign, tenths / TENTHS_PER_UNIT, tenths % TENTHS_PER_UNIT);
}

static void print_sensor(const char *name, const samples_stats_t *st)
{
  printf("%s:", name);
  if (st->count == 0U) {
    printf(" no data");
  } else {
    print_tenths("avg", st->avg);
    print_tenths("min", st->min);
    print_tenths("max", st->max);
  }
  printf(" n=%" PRIu32 " drop=%" PRIu32, st->count, st->dropped);
}

static void report_task(void *arg)
{
  (void)arg;
  TickType_t last_wake = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(REPORT_PERIOD_MS));

    const samples_stats_t t = sensor_take(&s_temp);
    const samples_stats_t h = sensor_take(&s_hum);

    // Друк - поза м'ютексом: датчики не чекають, поки UART передає рядок.
    print_sensor(s_temp.name, &t);
    printf(" | ");
    print_sensor(s_hum.name, &h);
    printf(" | free heap: %" PRIu32 " min free heap: %" PRIu32 "\n", esp_get_free_heap_size(),
           esp_get_minimum_free_heap_size());
    printf("stack HWM: temp %u of %" PRIu32 ", hum %u of %" PRIu32 ", report %u of %" PRIu32 "\n",
           (unsigned)uxTaskGetStackHighWaterMark(s_temp.task), SENSOR_STACK_BYTES,
           (unsigned)uxTaskGetStackHighWaterMark(s_hum.task), SENSOR_STACK_BYTES,
           (unsigned)uxTaskGetStackHighWaterMark(NULL), REPORT_STACK_BYTES);
  }
}

static void sensor_start(sensor_t *s, float *storage, uint32_t capacity)
{
  samples_init(&s->samples, storage, capacity);
  s->lock = xSemaphoreCreateMutexStatic(&s->lock_buf);
  configASSERT(s->lock != NULL);
  s->task = xTaskCreateStatic(sensor_task, s->name, SENSOR_STACK_BYTES, s, SENSOR_PRIO, s->stack, &s->task_buf);
  configASSERT(s->task != NULL);
}

void app_main(void)
{
  const uint32_t heap_before = esp_get_free_heap_size();

  sensor_start(&s_temp, s_temp_data, TEMP_CAPACITY);
  sensor_start(&s_hum, s_hum_data, HUM_CAPACITY);
  const TaskHandle_t report = xTaskCreateStatic(report_task, "report", REPORT_STACK_BYTES, NULL, REPORT_PRIO,
                                                s_report_stack, &s_report_buf);
  configASSERT(report != NULL);

  // Ті самі числа: задачі, стеки, м'ютекси і буфери лежать у .bss, а не в heap.
  printf("free heap before tasks: %" PRIu32 ", after: %" PRIu32 "\n", heap_before, esp_get_free_heap_size());
}
