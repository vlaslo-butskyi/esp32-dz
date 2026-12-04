// ДЗ 6.6: логер у лісі. Deep sleep між перевірками, тривога за кнопкою, light sleep у задачі.
//
//   Фаза 1, планова перевірка: таймер RTC будить раз на 10 с -> АЦП -> журнал -> deep sleep.
//   Фаза 2, тривога: кнопка (EXT0) будить одразу -> «Увага, тригер! ... N планових перевірок».
//   Фаза 3, передача: задача link -> «Встановлення з'єднання...» -> HELLO базі на UART1 ->
//           light sleep рівно 4 с, відповідь бази будить через UART -> журнал зі стеку задачі
//           в монітор порту і в базу -> ACK -> «Дані успішно відправлені!» -> фаза 1.
//
// Deep sleep - це перезапуск: app_main() стартує з початку, звичайна RAM обнулена. Тому
// журнал і розклад лежать у RTC-пам'яті (RTC_DATA_ATTR). Light sleep у задачі link нічого
// не перезапускає: виконання йде з наступного рядка, стек і локальні змінні цілі.
//
// База - STM32 (../base_stm32). Без бази логер чекає 4 с, пише журнал тільки в монітор
// порту і вважає передачу успішною: це варіант умови «монітор порту - просто очікування».
//
// Журнал, розклад і протокол бази - у ../common, чисті функції з тестами на ПК.

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "driver/uart.h"
#include "driver/uart_wakeup.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_rtc_time.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "link_proto.h"
#include "logbook.h"
#include "schedule.h"

// Датчик тривоги: тактова кнопка, другий контакт на GND. Натиснута = 0.
// GPIO 5 - RTC GPIO (на ESP32-S3 це GPIO 0-21), тому EXT0 бачить його і в deep sleep.
// GPIO 15 і 16 не підходять: це пади кварцу 32 кГц (X32P/X32N). Плата показала: після
// пробудження EXT0 від GPIO 16 сусідній GPIO 17 (TX до бази) лежить у 0, і HELLO не доходить.
#define TAMPER_PIN      GPIO_NUM_5
#define TAMPER_ACTIVE   ((int)0)  // рівень, який будить чип; тип - як у gpio_get_level()
#define TAMPER_RELEASED ((int)1)  // підтяжка до 3V3

// Аналоговий датчик: потенціометр 10 кОм. Повзунок на GPIO 1 = ADC1_CH0.
// Верхній вивід - на GPIO 2, а не на 3V3: живлення тільки на час виміру.
// Від 3V3 потенціометр споживав би 3,3 В / 10 кОм = 330 мкА і в сні.
#define POT_POWER_PIN GPIO_NUM_2
#define POT_UNIT      ADC_UNIT_1
#define POT_CHANNEL   ADC_CHANNEL_0
#define POT_ATTEN     ADC_ATTEN_DB_12  // діапазон до ~3,1 В
#define POT_SAMPLES   UINT32_C(16)
#define POT_SETTLE_US UINT32_C(100)  // напруга на повзунку встановлюється після ввімкнення

#define CHECK_PERIOD_MS UINT32_C(10000)
#define LINK_WAIT_MS    UINT32_C(4000)   // «очікує відповідь рівно 4 с»
#define LINK_TIMEOUT_MS UINT32_C(10000)  // app_main більше не чекає задачу link

// База STM32 на UART1. GPIO 17 і 18 - піни IO MUX для UART1: пробудження з light sleep
// рахує фронти на RX.
#define BASE_UART       UART_NUM_1
// Причина пробудження від UART1. ESP_SLEEP_WAKEUP_UART - це тільки UART0: з ним плата
// прокидалася від бази, а код не бачив цього.
#define BASE_WAKE_CAUSE ESP_SLEEP_WAKEUP_UART1
#define BASE_TX_PIN     GPIO_NUM_17  // -> PA10 (USART1_RX) STM32
#define BASE_RX_PIN     GPIO_NUM_18  // <- PA9 (USART1_TX) STM32
#define BASE_BAUD       ((int)115200)    // тип поля uart_config_t.baud_rate
#define BASE_RX_BUF     ((int)256)       // тип параметра uart_driver_install()
#define BASE_WAKE_EDGES ((uint16_t)3)    // мінімальний поріг пробудження UART
#define BASE_LINE_MS    UINT32_C(100)    // після пробудження: скільки чекати рядки від бази
#define ACK_TIMEOUT_MS  UINT32_C(1000)   // база рахує суму і відповідає ACK

// Пробудження EXT0 - за рівнем. Якщо заснути з натиснутою кнопкою, чип одразу прокинеться
// знову. Тому перед сном кнопка має бути відпущена 30 мс поспіль. Ті самі 30 мс - брязкіт
// після пробудження від кнопки в light sleep.
#define RELEASE_POLL_MS    UINT32_C(10)
#define RELEASE_STABLE_MS  UINT32_C(30)
#define RELEASE_TIMEOUT_MS UINT32_C(3000)  // залипла кнопка не забирає сон назавжди

#define LINK_STACK_BYTES UINT32_C(6144)  // у стеку знімок журналу, 728 байт
#define LINK_PRIO        ((UBaseType_t)5)
// Ядро 0, як app_main: задача, яка викликає light sleep, і переривання UART1 на одному ядрі.
#define LINK_CORE        ((BaseType_t)0)
#define VALUES_PER_LINE  ((uint16_t)10)  // тип індексу журналу

// 360 відліків по ~6 байт на 115200 бод - ~0,2 с. Разом з вікном і ACK менше за тайм-аут.
_Static_assert(LINK_TIMEOUT_MS > LINK_WAIT_MS + ACK_TIMEOUT_MS + 1000,
               "app_main must wait longer than the whole link session");
_Static_assert(BASE_LINE_MS > PROTO_WAKE_GAP_MS, "LISTEN comes PROTO_WAKE_GAP_MS after the wake");
_Static_assert(RELEASE_TIMEOUT_MS < CHECK_PERIOD_MS, "the release wait must fit into one period");

static const char *TAG = "logger";

// ---------------------------------------------------------------------------
// RTC-пам'ять: переживає deep sleep. Після увімкнення живлення - нулі.
// ---------------------------------------------------------------------------
RTC_DATA_ATTR static logbook_t s_log;
RTC_DATA_ATTR static uint32_t  s_next_check_ms;  // час наступної планової перевірки
// Кнопку тримають, і тривогу за це натискання вже оброблено. Скидається, коли кнопку
// відпустили. У RTC-пам'яті: затиснута кнопка не дає нову тривогу на кожному пробудженні.
RTC_DATA_ATTR static bool s_tamper_held;

// Звичайна RAM: живе тільки до наступного deep sleep.
// Кнопку натиснули під час передачі. Після передачі буде ще одна тривога.
static bool         s_tamper_again;
static TaskHandle_t main_task;
static StaticTask_t link_tcb;
static StackType_t  link_stack[LINK_STACK_BYTES];

// Час за лічильником RTC, мс від увімкнення живлення. Лічильник рахує і в сні.
static uint32_t now_ms(void)
{
  return (uint32_t)(esp_rtc_get_time_us() / 1000);
}

// Останній рядок логу має вийти з UART до сну. fflush() переносить буфер stdio у FIFO UART.
// Перед deep sleep ESP-IDF сам чекає, поки FIFO спорожніє. Перед light sleep - ні: він
// ставить вивід на паузу, і рядок вийде тільки після пробудження. Плата показала це:
// «Увага, тригер!» прийшов на ПК на 4 с пізніше. Тому тут чекаємо кінця передачі.
static void console_flush(void)
{
  fflush(stdout);
  uart_wait_tx_idle_polling((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM);
}

// ---------------------------------------------------------------------------
// Датчики
// ---------------------------------------------------------------------------
// Після пробудження від EXT0 пін підключений до RTC. gpio_config() повертає його в
// цифровий вхід з підтяжкою, щоб прочитати рівень перед сном.
static void tamper_init(void)
{
  gpio_config_t cfg = {
    .pin_bit_mask = 1ULL << TAMPER_PIN,
    .mode         = GPIO_MODE_INPUT,
    .pull_up_en   = GPIO_PULLUP_ENABLE,
    .pull_down_en = GPIO_PULLDOWN_DISABLE,
    .intr_type    = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&cfg));
}

static bool tamper_active(void)
{
  return gpio_get_level(TAMPER_PIN) == TAMPER_ACTIVE;
}

// Стан кнопки перед deep sleep.
typedef enum {
  TAMPER_IDLE,   // відпущена 30 мс поспіль: EXT0 розбудить на наступне натискання
  TAMPER_STUCK,  // затиснута довше за RELEASE_TIMEOUT_MS: цей сон будить тільки таймер
  TAMPER_NEW,    // нова тривога, поки чип не спав: обробити до сну
} tamper_state_t;

// EXT0 бачить натискання тільки в deep sleep. Натискання під час перевірки або передачі
// без цієї функції загубилося б: чип дочекався б відпускання і заснув.
static tamper_state_t tamper_before_sleep(void)
{
  if (s_tamper_again) {
    return TAMPER_NEW;
  }
  uint32_t stable_ms = 0;
  for (uint32_t waited_ms = 0; waited_ms < RELEASE_TIMEOUT_MS; waited_ms += RELEASE_POLL_MS) {
    if (tamper_active()) {
      if (!s_tamper_held) {
        return TAMPER_NEW;
      }
      stable_ms = 0;  // ще тримають або брязкіт відпускання
    } else {
      stable_ms += RELEASE_POLL_MS;
      if (stable_ms >= RELEASE_STABLE_MS) {
        s_tamper_held = false;
        return TAMPER_IDLE;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(RELEASE_POLL_MS));
  }
  return TAMPER_STUCK;
}

// Кнопка як джерело пробудження з light sleep. Рівень, як у EXT0, тут не підходить:
// затиснута кнопка будила б чип без кінця. Тому чип чекає протилежний рівень:
// відпущена кнопка будить натисканням, затиснута - відпусканням.
static void tamper_watch_arm(void)
{
  bool active = tamper_active();
  if (!active) {
    s_tamper_held = false;  // відпускання побачили: наступне натискання - нова тривога
  }
  ESP_ERROR_CHECK(gpio_wakeup_enable(TAMPER_PIN, active ? GPIO_INTR_HIGH_LEVEL : GPIO_INTR_LOW_LEVEL));
  ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup());
}

// Після пробудження від кнопки: брязкіт минає, потім рівень.
static void tamper_watch_wake(void)
{
  vTaskDelay(pdMS_TO_TICKS(RELEASE_STABLE_MS));
  if (tamper_active() && !s_tamper_held) {
    s_tamper_held  = true;
    s_tamper_again = true;
    ESP_LOGW(TAG, "кнопку тривоги натиснули під час передачі: після неї буде ще одна тривога");
  }
}

// Живлення потенціометра. Вимкнений рівень 0 тримає gpio_hold_en(): для RTC GPIO
// фіксація працює і в deep sleep. Без неї пін у сні не керований.
static void pot_power(bool on)
{
  gpio_hold_dis(POT_POWER_PIN);  // поки фіксація ввімкнена, рівень не змінюється
  gpio_config_t cfg = {
    .pin_bit_mask = 1ULL << POT_POWER_PIN,
    .mode         = GPIO_MODE_OUTPUT,
    .pull_up_en   = GPIO_PULLUP_DISABLE,
    .pull_down_en = GPIO_PULLDOWN_DISABLE,
    .intr_type    = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&cfg));
  ESP_ERROR_CHECK(gpio_set_level(POT_POWER_PIN, on ? 1 : 0));
  if (!on) {
    ESP_ERROR_CHECK(gpio_hold_en(POT_POWER_PIN));
  }
}

// Помилка АЦП повертає false. Логер записує збій у журнал і спить далі.
// Перезавантаження через ESP_ERROR_CHECK стерло б журнал: після reset без deep sleep
// завантажувач знову заповнює RTC-пам'ять нулями.
static bool pot_read_mv(int *mv)
{
  adc_oneshot_unit_handle_t   adc      = NULL;
  adc_cali_handle_t           cali     = NULL;
  adc_oneshot_unit_init_cfg_t unit_cfg = {.unit_id = POT_UNIT};
  adc_oneshot_chan_cfg_t      chan_cfg = {.atten = POT_ATTEN, .bitwidth = ADC_BITWIDTH_DEFAULT};
  adc_cali_curve_fitting_config_t cali_cfg = {
    .unit_id  = POT_UNIT,
    .chan     = POT_CHANNEL,
    .atten    = POT_ATTEN,
    .bitwidth = ADC_BITWIDTH_DEFAULT,
  };
  if (adc_oneshot_new_unit(&unit_cfg, &adc) != ESP_OK ||
      adc_oneshot_config_channel(adc, POT_CHANNEL, &chan_cfg) != ESP_OK ||
      adc_cali_create_scheme_curve_fitting(&cali_cfg, &cali) != ESP_OK) {
    return false;
  }

  pot_power(true);
  esp_rom_delay_us(POT_SETTLE_US);
  bool     ok  = true;
  uint32_t sum = 0;
  for (uint32_t i = 0; ok && i < POT_SAMPLES; i++) {
    int raw = 0;
    ok = adc_oneshot_read(adc, POT_CHANNEL, &raw) == ESP_OK;
    sum += (uint32_t)raw;  // 0..4095, 16 відліків вміщуються
  }
  pot_power(false);
  return ok && adc_cali_raw_to_voltage(cali, (int)(sum / POT_SAMPLES), mv) == ESP_OK;
}

// ---------------------------------------------------------------------------
// Фаза 1: планова перевірка
// ---------------------------------------------------------------------------
// now - час старту app_main за лічильником RTC. Різниця між перевірками в лозі = період.
static void routine_check(uint32_t now)
{
  s_next_check_ms += CHECK_PERIOD_MS;  // слот наступної перевірки, від розкладу, а не від «зараз»

  int mv = 0;
  if (pot_read_mv(&mv)) {
    logbook_add(&s_log, (uint16_t)mv);
    ESP_LOGI(TAG, "планова перевірка #%" PRIu32 ": %d мВ, RTC %" PRIu32 " мс", s_log.checks, mv, now);
  } else {
    logbook_add(&s_log, LOG_ADC_ERROR);
    ESP_LOGW(TAG, "планова перевірка #%" PRIu32 ": помилка АЦП, у журналі ERR, RTC %" PRIu32 " мс",
             s_log.checks, now);
  }
}

// ---------------------------------------------------------------------------
// Фаза 3: задача link і база STM32 на UART1
// ---------------------------------------------------------------------------
// UART1 тактується від XTAL. Частота APB змінюється, коли чип входить у light sleep і
// виходить з нього. Від APB швидкість UART після пробудження була б неправильна.
static void base_uart_init(void)
{
  uart_config_t cfg = {
    .baud_rate  = BASE_BAUD,
    .data_bits  = UART_DATA_8_BITS,
    .parity     = UART_PARITY_DISABLE,
    .stop_bits  = UART_STOP_BITS_1,
    .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
    .source_clk = UART_SCLK_XTAL,
  };
  ESP_ERROR_CHECK(uart_driver_install(BASE_UART, BASE_RX_BUF, 0, 0, NULL, 0));
  ESP_ERROR_CHECK(uart_param_config(BASE_UART, &cfg));
  ESP_ERROR_CHECK(uart_set_pin(BASE_UART, BASE_TX_PIN, BASE_RX_PIN, UART_PIN_NO_CHANGE,
                               UART_PIN_NO_CHANGE));
  // Без бази RX не підключений. Підтяжка тримає рівень спокою UART, шум не будить логер.
  ESP_ERROR_CHECK(gpio_pullup_en(BASE_RX_PIN));
  // Пробудження: BASE_WAKE_EDGES фронтів на RX. Символи, які розбудили чип, UART не приймає.
  // ESP32-S3 вміє тільки цей режим пробудження UART (поріг фронтів).
  uart_wakeup_cfg_t wake = {
    .wakeup_mode       = UART_WK_MODE_ACTIVE_THRESH,
    .rx_edge_threshold = BASE_WAKE_EDGES,
  };
  ESP_ERROR_CHECK(uart_wakeup_setup(BASE_UART, &wake));
}

static void base_send(const char *line)
{
  uart_write_bytes(BASE_UART, line, strlen(line));
  uart_write_bytes(BASE_UART, "\n", 1);
}

// Рядок від бази до '\n'. Поки байтів немає, задача в стані Blocked.
// false - за timeout_ms рядок не прийшов. Задовгий рядок обрізається.
static bool base_read_line(char *line, size_t size, uint32_t timeout_ms)
{
  size_t     n     = 0;
  TickType_t start = xTaskGetTickCount();
  TickType_t limit = pdMS_TO_TICKS(timeout_ms);
  for (;;) {
    TickType_t spent = xTaskGetTickCount() - start;
    uint8_t    c     = 0;
    if (spent >= limit || uart_read_bytes(BASE_UART, &c, 1, limit - spent) != 1) {
      return false;
    }
    if (c == '\n') {
      line[n] = '\0';
      return true;
    }
    if (c != '\r' && n + 1 < size) {
      line[n++] = (char)c;
    }
  }
}

// «Очікує відповідь рівно 4 с». Задача спить у light sleep до дедлайну. Відповідь бази
// будить чип через UART1: задача читає рядки і засинає знову до того самого дедлайну.
// Кнопка тривоги теж будить чип, але вікно не обриває: нове натискання задача запам'ятовує,
// а app_main() обробить його після передачі.
// Повертає, через скільки мс від початку вікна прийшов LISTEN, або -1.
static int32_t wait_for_base(int64_t start_us, uint32_t window_ms, uint32_t *uart_wakes)
{
  int64_t deadline_us = start_us + (int64_t)window_ms * 1000;
  int32_t listen_ms   = -1;
  int64_t left_us     = 0;
  while ((left_us = deadline_us - esp_timer_get_time()) > 0) {
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup((uint64_t)left_us));
    if (listen_ms < 0) {
      ESP_ERROR_CHECK(esp_sleep_enable_uart_wakeup(BASE_UART));
    }
    tamper_watch_arm();
    console_flush();
    if (esp_light_sleep_start() != ESP_OK) {
      // Сон відхилено, напр. залишок вікна закороткий. Задача чекає в стані Blocked.
      TickType_t ticks = pdMS_TO_TICKS((uint32_t)(left_us / 1000));
      vTaskDelay(ticks > 0 ? ticks : 1);
      continue;
    }
    // Сюди виконання повертається після light sleep: та сама задача, той самий стек.
    uint32_t causes = esp_sleep_get_wakeup_causes();
    if (causes & BIT(ESP_SLEEP_WAKEUP_GPIO)) {
      tamper_watch_wake();
    }
    if (causes & BIT(BASE_WAKE_CAUSE)) {
      (*uart_wakes)++;
      char line[16];
      while (base_read_line(line, sizeof line, BASE_LINE_MS)) {
        if (listen_ms < 0 && strcmp(line, PROTO_LISTEN) == 0) {
          listen_ms = (int32_t)((esp_timer_get_time() - start_us) / 1000);
        }
      }
    }
  }
  ESP_ERROR_CHECK(gpio_wakeup_disable(TAMPER_PIN));
  return listen_ms;
}

// Журнал у базу: DATA, відліки, END. Потім задача чекає ACK і звіряє його зі знімком.
static bool send_to_base(const logbook_t *log)
{
  char line[40];
  uart_flush_input(BASE_UART);  // залишки після LISTEN
  snprintf(line, sizeof line, PROTO_DATA " %" PRIu32 " %u", log->checks, log->count);
  base_send(line);
  for (uint16_t i = 0; i < log->count; i++) {
    snprintf(line, sizeof line, "%u", logbook_at(log, i));
    base_send(line);
  }
  base_send(PROTO_END);

  while (base_read_line(line, sizeof line, ACK_TIMEOUT_MS)) {
    uint32_t checks = 0;
    uint32_t count  = 0;
    uint32_t sum    = 0;
    if (proto_parse_ack(line, &checks, &count, &sum)) {
      bool match = checks == log->checks && count == log->count && sum == logbook_sum(log);
      ESP_LOGI("link", "база: %s, сума логера %" PRIu32 ": %s", line, logbook_sum(log),
               match ? "збіг" : "НЕ ЗБІГ");
      return match;
    }
    if (strcmp(line, PROTO_NAK) == 0) {
      ESP_LOGE("link", "база: NAK, дані дійшли не всі");
      return false;
    }
  }
  ESP_LOGE("link", "база не підтвердила прийом за %" PRIu32 " мс", ACK_TIMEOUT_MS);
  return false;
}

// Монітор порту: відліки по VALUES_PER_LINE у рядку.
static void print_logbook(const logbook_t *log)
{
  ESP_LOGI("link", "планових перевірок: %" PRIu32 ", відліків у журналі: %u, переписано: %" PRIu32,
           log->checks, log->count, log->checks - log->count);
  char line[64];
  int  len = 0;
  for (uint16_t i = 0; i < log->count; i++) {
    uint16_t mv = logbook_at(log, i);
    if (mv == LOG_ADC_ERROR) {
      len += snprintf(line + len, sizeof line - (size_t)len, " ERR");
    } else {
      len += snprintf(line + len, sizeof line - (size_t)len, " %u", mv);
    }
    if ((i + 1) % VALUES_PER_LINE == 0 || i + 1 == log->count) {
      ESP_LOGI("link", "мВ:%s", line);
      len = 0;
    }
  }
}

static void link_task(void *arg)
{
  (void)arg;
  // Знімок журналу - локальна змінна, на стеку цієї задачі.
  logbook_t snapshot = s_log;
  ESP_LOGI("link", "Встановлення з'єднання...");
  base_send(PROTO_HELLO);
  // uart_write_bytes() повертається, коли HELLO уже у FIFO, а не в лінії. Light sleep ставить
  // UART на паузу, тому без очікування HELLO вийшов би тільки після кінця вікна.
  ESP_ERROR_CHECK(uart_wait_tx_done(BASE_UART, pdMS_TO_TICKS(BASE_LINE_MS)));

  int64_t  start_us   = esp_timer_get_time();
  uint32_t uart_wakes = 0;
  int32_t  listen_ms  = wait_for_base(start_us, LINK_WAIT_MS, &uart_wakes);
  int64_t  waited_ms  = (esp_timer_get_time() - start_us) / 1000;
  bool     intact     = memcmp(&snapshot, &s_log, sizeof snapshot) == 0;
  ESP_LOGI("link", "очікування %" PRId64 " мс у light sleep, пробуджень від UART: %" PRIu32
           ", знімок на стеку %s", waited_ms, uart_wakes, intact ? "цілий" : "ЗМІНИВСЯ");

  print_logbook(&snapshot);
  bool sent = true;
  if (listen_ms >= 0) {
    ESP_LOGI("link", "база відповіла LISTEN через %" PRId32 " мс, передаю журнал", listen_ms);
    sent = send_to_base(&snapshot);
  } else {
    ESP_LOGI("link", "база не відповіла: журнал тільки в моніторі порту");
  }

  if (sent) {
    logbook_clear(&s_log);  // скидання тільки після передачі: інакше дані можна втратити
    ESP_LOGI("link", "Дані успішно відправлені!");
  } else {
    ESP_LOGE("link", "передача не вдалася, журнал не очищено: піде з наступною тривогою");
  }

  xTaskNotifyGive(main_task);
  vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Фаза 2: тривога
// ---------------------------------------------------------------------------
static void tamper_event(void)
{
  s_tamper_held  = true;
  s_tamper_again = false;
  ESP_LOGW(TAG, "Увага, тригер! До цього моменту система пройшла %" PRIu32 " планових перевірок",
           s_log.checks);

  // UART до бази потрібен тільки для тривоги, планова перевірка його не вмикає. Друга тривога
  // в тому самому пробудженні бере вже встановлений драйвер: повторний uart_driver_install()
  // повертає помилку, і плата показала перезапуск від ESP_ERROR_CHECK.
  if (!uart_is_driver_installed(BASE_UART)) {
    base_uart_init();
  }

  main_task = xTaskGetCurrentTaskHandle();
  // Зі статичними буферами функція не повертає NULL. Перевірка - на випадок майбутніх змін.
  if (xTaskCreateStaticPinnedToCore(link_task, "link", LINK_STACK_BYTES, NULL, LINK_PRIO,
                                    link_stack, &link_tcb, LINK_CORE) == NULL) {
    ESP_LOGE(TAG, "задача link не створена, журнал не очищено");
    return;
  }

  // app_main у стані Blocked, поки link чекає і передає. Процесор вільний.
  if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(LINK_TIMEOUT_MS)) == 0) {
    ESP_LOGE(TAG, "передача не завершилась за %" PRIu32 " мс, журнал не очищено", LINK_TIMEOUT_MS);
  }
}

// ---------------------------------------------------------------------------
// Сон до наступної події
// ---------------------------------------------------------------------------
// tamper_armed - кнопка відпущена, EXT0 можна вмикати.
static void deep_sleep(bool tamper_armed)
{
  pot_power(false);  // і після першого старту, коли АЦП ще не вмикався
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);

  if (tamper_armed) {
    ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(TAMPER_PIN, TAMPER_ACTIVE));
    // Підтяжка цифрового GPIO в deep sleep вимкнена разом з цифровим доменом.
    // Рівень 1 тримає підтяжка RTC.
    ESP_ERROR_CHECK(rtc_gpio_pullup_en(TAMPER_PIN));
    ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(TAMPER_PIN));
  } else {
    ESP_LOGW(TAG, "кнопка тривоги затиснута > %" PRIu32 " мс, цей сон будить тільки таймер",
             RELEASE_TIMEOUT_MS);
  }

  uint32_t sleep_ms = schedule_sleep_ms(&s_next_check_ms, now_ms(), CHECK_PERIOD_MS);
  ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup((uint64_t)sleep_ms * 1000));
  ESP_LOGI(TAG, "deep sleep %" PRIu32 " мс, далі перевірка #%" PRIu32, sleep_ms, s_log.checks + 1);
  // ROM після пробудження друкує ~250 символів, це ~22 мс на 115200 бод. Функція вимикає
  // цей лог тільки на одне пробудження: біт у регістрі RTC, не eFuse.
  esp_deep_sleep_disable_rom_logging();
  console_flush();
  esp_deep_sleep_start();  // не повертається: пробудження = старт app_main() з початку
}

// Журнал порожній, перша перевірка через CHECK_PERIOD_MS від цього моменту.
static void start_fresh(uint32_t now)
{
  logbook_clear(&s_log);
  s_next_check_ms = now;  // слот уже настав: deep_sleep() візьме наступний, now + 10 с
}

void app_main(void)
{
  // sdkconfig.defaults ставить рівень WARN за замовчуванням: лог старту ESP-IDF на 115200 бод
  // тримав би чип активним після кожного пробудження. Свої теги - на рівні INFO.
  esp_log_level_set(TAG, ESP_LOG_INFO);
  esp_log_level_set("link", ESP_LOG_INFO);

  // Спочатку причина, потім дія. Біти можуть бути встановлені разом, тому без switch.
  uint32_t causes = esp_sleep_get_wakeup_causes();
  uint32_t now    = now_ms();
  tamper_init();

  if (causes & BIT(ESP_SLEEP_WAKEUP_UNDEFINED)) {
    ESP_LOGI(TAG, "перший старт: перевірка раз на %" PRIu32 " мс, тривога GPIO %d, АЦП GPIO 1",
             CHECK_PERIOD_MS, TAMPER_PIN);
    start_fresh(now);
  } else if (!logbook_valid(&s_log)) {
    ESP_LOGE(TAG, "журнал у RTC-пам'яті пошкоджено: очищено, розклад з цього моменту");
    start_fresh(now);
  }
  if (causes & BIT(ESP_SLEEP_WAKEUP_TIMER)) {
    routine_check(now);
  }
  if (causes & BIT(ESP_SLEEP_WAKEUP_EXT0)) {
    tamper_event();
  }
  uint32_t known = BIT(ESP_SLEEP_WAKEUP_UNDEFINED) | BIT(ESP_SLEEP_WAKEUP_TIMER) | BIT(ESP_SLEEP_WAKEUP_EXT0);
  if ((causes & known) == 0) {
    ESP_LOGE(TAG, "неочікувана причина пробудження, маска 0x%08" PRIx32, causes);
  }

  // Тривога, поки чип не спав: під час планової перевірки або під час передачі.
  tamper_state_t tamper;
  while ((tamper = tamper_before_sleep()) == TAMPER_NEW) {
    ESP_LOGW(TAG, "тривога, поки чип не спав");
    tamper_event();
  }
  deep_sleep(tamper == TAMPER_IDLE);
}
