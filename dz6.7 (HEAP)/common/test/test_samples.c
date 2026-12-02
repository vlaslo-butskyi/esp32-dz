// Тести спільного коду ДЗ 6.7 на ПК: ./run.sh
// Кожен тест викликає функції напряму і сам задає виміри.

#include <stdbool.h>
#include <stdio.h>

#include "samples.h"

static int checks;
static int failures;

#define CHECK(cond) check((cond), #cond, __LINE__)

static void check(bool ok, const char *text, int line)
{
  checks++;
  if (!ok) {
    failures++;
    printf("  FAIL line %d: %s\n", line, text);
  }
}

static void test_empty(void)
{
  // Датчик «завис» на все вікно: вимірів немає, звіт має це показати.
  float data[4];
  samples_t s;
  samples_init(&s, data, 4);
  samples_stats_t st = samples_take(&s);
  CHECK(st.count == 0);
  CHECK(st.dropped == 0);
}

static void test_stats(void)
{
  float data[4];
  samples_t s;
  samples_init(&s, data, 4);
  CHECK(samples_add(&s, 25.0f));
  CHECK(samples_add(&s, 20.0f));
  CHECK(samples_add(&s, 30.0f));
  samples_stats_t st = samples_take(&s);
  CHECK(st.count == 3);
  CHECK(st.avg == 25.0f);
  CHECK(st.min == 20.0f);
  CHECK(st.max == 30.0f);
}

static void test_take_clears(void)
{
  // Наступне вікно починається з нуля і не бачить вимірів попереднього.
  float data[4];
  samples_t s;
  samples_init(&s, data, 4);
  samples_add(&s, 10.0f);
  samples_take(&s);
  CHECK(samples_take(&s).count == 0);

  samples_add(&s, 50.0f);
  samples_stats_t st = samples_take(&s);
  CHECK(st.count == 1);
  CHECK(st.min == 50.0f);
  CHECK(st.max == 50.0f);
}

static void test_full(void)
{
  // Буфер на 4 виміри, прийшло 6: два відкинуто і пораховано, за межу масиву нічого не записано.
  float data[5];
  data[4] = -1.0f;  // клітинка за межею буфера, має лишитися як є
  samples_t s;
  samples_init(&s, data, 4);
  CHECK(samples_add(&s, 1.0f));
  CHECK(samples_add(&s, 2.0f));
  CHECK(samples_add(&s, 3.0f));
  CHECK(samples_add(&s, 4.0f));
  CHECK(!samples_add(&s, 100.0f));
  CHECK(!samples_add(&s, 200.0f));
  CHECK(data[4] == -1.0f);

  samples_stats_t st = samples_take(&s);
  CHECK(st.count == 4);
  CHECK(st.dropped == 2);
  CHECK(st.max == 4.0f);  // відкинуті 100 і 200 у статистику не потрапили

  // Після звіту лічильник відкинутих теж з нуля, буфер знову приймає виміри.
  CHECK(samples_add(&s, 5.0f));
  CHECK(samples_take(&s).dropped == 0);
}

static void test_values_outside_old_limits(void)
{
  // Вихідний код починав min з 1000 і max з -1000. Вимір 1500 давав min = 1000.
  float data[4];
  samples_t s;
  samples_init(&s, data, 4);
  samples_add(&s, 1500.0f);
  samples_stats_t st = samples_take(&s);
  CHECK(st.min == 1500.0f);
  CHECK(st.max == 1500.0f);
}

int main(void)
{
  test_empty();
  test_stats();
  test_take_clears();
  test_full();
  test_values_outside_old_limits();
  printf("%d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
