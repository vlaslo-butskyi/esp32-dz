// Тести спільного коду ДЗ 6.6 на ПК: ./run.sh
// Кожен тест викликає функції напряму і сам задає час і відліки.

#include <stdbool.h>
#include <stdio.h>

#include "link_proto.h"
#include "logbook.h"
#include "schedule.h"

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

// ---------------------------------------------------------------------------
// Журнал
// ---------------------------------------------------------------------------
static void test_logbook_add(void)
{
  static logbook_t log;
  logbook_clear(&log);
  CHECK(log.checks == 0 && log.count == 0);

  logbook_add(&log, 100);
  logbook_add(&log, 200);
  logbook_add(&log, LOG_ADC_ERROR);  // збій АЦП - теж перевірка, і він видно в журналі
  CHECK(log.checks == 3);
  CHECK(log.count == 3);
  CHECK(logbook_at(&log, 0) == 100);
  CHECK(logbook_at(&log, 1) == 200);
  CHECK(logbook_at(&log, 2) == LOG_ADC_ERROR);
}

static void test_logbook_full(void)
{
  // Журнал повний: новий відлік переписує найстаріший, перевірки рахуються далі.
  static logbook_t log;
  logbook_clear(&log);
  for (uint16_t i = 0; i < LOG_CAPACITY + 5; i++) {
    logbook_add(&log, i);
  }
  CHECK(log.checks == LOG_CAPACITY + 5);
  CHECK(log.count == LOG_CAPACITY);
  CHECK(logbook_at(&log, 0) == 5);                                // 0..4 переписано
  CHECK(logbook_at(&log, LOG_CAPACITY - 1) == LOG_CAPACITY + 4);  // найновіший
  CHECK(logbook_valid(&log));
}

static void test_logbook_clear_after_send(void)
{
  // Після передачі журнал порожній, а наступна перевірка знову перша.
  static logbook_t log;
  logbook_clear(&log);
  logbook_add(&log, 100);
  logbook_add(&log, 200);
  logbook_clear(&log);
  logbook_add(&log, 300);
  CHECK(log.checks == 1);
  CHECK(log.count == 1);
  CHECK(logbook_at(&log, 0) == 300);
}

static void test_logbook_valid(void)
{
  // Пошкоджені індекси: logbook_add записав би за межі масиву.
  static logbook_t log;
  logbook_clear(&log);
  CHECK(logbook_valid(&log));

  log.first = LOG_CAPACITY;
  CHECK(!logbook_valid(&log));

  logbook_clear(&log);
  log.count  = LOG_CAPACITY + 1;
  log.checks = LOG_CAPACITY + 1;
  CHECK(!logbook_valid(&log));

  logbook_clear(&log);
  log.count = 2;  // відліків більше, ніж перевірок
  log.checks = 1;
  CHECK(!logbook_valid(&log));
}

// ---------------------------------------------------------------------------
// Розклад, період 10 000 мс
// ---------------------------------------------------------------------------
static void test_schedule_routine(void)
{
  // Перевірка в слоті 10 000 мс. Робота після пробудження тривала 40 мс.
  // Наступний слот 20 000: спати 9 960 мс, а не 10 000.
  uint32_t next = 20000;
  CHECK(schedule_sleep_ms(&next, 10040, 10000) == 9960);
  CHECK(next == 20000);
}

static void test_schedule_early_wake(void)
{
  // Таймер RTC розбудив на 2 мс раніше слоту 10 000. Наступний слот 20 000.
  uint32_t next = 20000;
  CHECK(schedule_sleep_ms(&next, 9998, 10000) == 10002);
  CHECK(next == 20000);
}

static void test_schedule_tamper(void)
{
  // Тривога о 13 000, наступний слот 20 000. Після тривоги о 17 500 спати до 20 000.
  uint32_t next = 20000;
  CHECK(schedule_sleep_ms(&next, 17500, 10000) == 2500);
  CHECK(next == 20000);

  // Тривога тривала до 21 000: слот 20 000 минув, наступний 30 000.
  next = 20000;
  CHECK(schedule_sleep_ms(&next, 21000, 10000) == 9000);
  CHECK(next == 30000);

  // Тривога тривала 13 с (3 с кнопка + 10 с тайм-аут передачі): минули слоти 20 000 і 30 000.
  next = 20000;
  CHECK(schedule_sleep_ms(&next, 33000, 10000) == 7000);
  CHECK(next == 40000);

  // Тривога закінчилась точно в слоті 20 000: він уже не попереду, наступний 30 000.
  next = 20000;
  CHECK(schedule_sleep_ms(&next, 20000, 10000) == 10000);
  CHECK(next == 30000);
}

static void test_schedule_wraparound(void)
{
  // Час у мс переповнився (49,7 доби). Слот 4 000 після переповнення ще попереду.
  uint32_t next = 4000;
  CHECK(schedule_sleep_ms(&next, UINT32_MAX - 999, 10000) == 5000);
  CHECK(next == 4000);

  // Слот UINT32_MAX - 1 999 минув до переповнення, now уже після переповнення.
  next = UINT32_MAX - 1999;  // наступні слоти: 8 000 і 18 000 після переповнення
  CHECK(schedule_sleep_ms(&next, 9000, 10000) == 9000);
  CHECK(next == 18000);
}

// ---------------------------------------------------------------------------
// Протокол логер <-> база
// ---------------------------------------------------------------------------
static void test_base_session(void)
{
  // Звичайна сесія: 2 відліки, сума 300. Сума логера має бути та сама.
  static logbook_t log;
  logbook_clear(&log);
  logbook_add(&log, 100);
  logbook_add(&log, 200);
  CHECK(logbook_sum(&log) == 300);

  base_rx_t rx;
  base_rx_init(&rx);
  CHECK(base_rx_line(&rx, "HELLO") == BASE_HELLO);
  CHECK(base_rx_line(&rx, "DATA 2 2") == BASE_IGNORE);
  CHECK(base_rx_line(&rx, "100") == BASE_IGNORE);
  CHECK(base_rx_line(&rx, "200") == BASE_IGNORE);
  CHECK(base_rx_line(&rx, "END") == BASE_DONE);
  CHECK(rx.checks == 2 && rx.received == 2 && rx.sum == 300);
}

static void test_base_bad_data(void)
{
  base_rx_t rx;
  base_rx_init(&rx);

  // Відліків менше, ніж в DATA: частину рядків загублено.
  base_rx_line(&rx, "DATA 3 3");
  base_rx_line(&rx, "100");
  CHECK(base_rx_line(&rx, "END") == BASE_FAIL);

  // Відліків більше, ніж в DATA.
  base_rx_line(&rx, "DATA 1 1");
  base_rx_line(&rx, "100");
  CHECK(base_rx_line(&rx, "100") == BASE_FAIL);

  // Зіпсований відлік. Після нього END уже не дає ACK.
  base_rx_line(&rx, "DATA 2 2");
  CHECK(base_rx_line(&rx, "1x0") == BASE_FAIL);
  CHECK(base_rx_line(&rx, "END") == BASE_IGNORE);

  // Відлік більший за 16 біт і рядок DATA без count.
  base_rx_line(&rx, "DATA 1 1");
  CHECK(base_rx_line(&rx, "70000") == BASE_FAIL);
  CHECK(base_rx_line(&rx, "DATA 1") == BASE_FAIL);
}

static void test_base_noise(void)
{
  // Між сесіями на лінії буває сміття: залишок UUUU, рядок без DATA.
  base_rx_t rx;
  base_rx_init(&rx);
  CHECK(base_rx_line(&rx, "UU") == BASE_IGNORE);
  CHECK(base_rx_line(&rx, "") == BASE_IGNORE);
  CHECK(base_rx_line(&rx, "END") == BASE_IGNORE);
  CHECK(base_rx_line(&rx, "1234") == BASE_IGNORE);
}

static void test_parse_ack(void)
{
  uint32_t checks = 0;
  uint32_t count  = 0;
  uint32_t sum    = 0;
  CHECK(proto_parse_ack("ACK 23 23 5667", &checks, &count, &sum));
  CHECK(checks == 23 && count == 23 && sum == 5667);

  CHECK(!proto_parse_ack("NAK", &checks, &count, &sum));
  CHECK(!proto_parse_ack("ACK 23 23", &checks, &count, &sum));             // немає суми
  CHECK(!proto_parse_ack("ACK 23 23 5667x", &checks, &count, &sum));       // сміття в кінці
  CHECK(!proto_parse_ack("ACK 4294967296 1 1", &checks, &count, &sum));    // більше за 32 біти
}

int main(void)
{
  test_logbook_add();
  test_logbook_full();
  test_logbook_clear_after_send();
  test_logbook_valid();
  test_schedule_routine();
  test_schedule_early_wake();
  test_schedule_tamper();
  test_schedule_wraparound();
  test_base_session();
  test_base_bad_data();
  test_base_noise();
  test_parse_ack();

  printf("%d checks, %d failed\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
