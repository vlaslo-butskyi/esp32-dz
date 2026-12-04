// ДЗ 6.6, база для логера на STM32F411 (Black Pill). Відповідає логеру ESP32-S3 по USART1.
//
//   HELLO        -> через BASE_REPLY_MS: UUUU (будить логер з light sleep), пауза, LISTEN
//   DATA ... END -> ACK <checks> <count> <sum>, якщо кількість відліків зійшлася, інакше NAK
//
// Розбір рядків - у ../common/link_proto.c. Логер збирає той самий файл.
// Між подіями ядро спить: __WFI() зупиняє такт ядра до переривання (режим Sleep Cortex-M).
// Будять ядро SysTick (раз на 1 мс) і USART1.
// Світлодіод PC13 горить від HELLO до ACK або NAK.

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "stm32f4xx_hal.h"

#include "link_proto.h"

#define LINK_TX_PIN GPIO_PIN_9   // USART1_TX, AF7 -> GPIO 18 ESP32-S3
#define LINK_RX_PIN GPIO_PIN_10  // USART1_RX, AF7 <- GPIO 17 ESP32-S3
#define LED_PIN     GPIO_PIN_13  // світлодіод плати, горить від 0
#define LINK_BAUD     UINT32_C(115200)
#define LINK_IRQ_PRIO UINT32_C(5)

#define BASE_REPLY_MS UINT32_C(1000)  // пауза перед LISTEN: логер за цей час засинає
#define RX_RING_SIZE  UINT32_C(512)   // байти від ISR до головного циклу
#define LINE_SIZE     UINT32_C(40)

static GPIO_TypeDef *const LINK_PORT = GPIOA;
static GPIO_TypeDef *const LED_PORT  = GPIOC;

static UART_HandleTypeDef huart1;

// Кільцевий буфер: ISR пише в rx_head, головний цикл читає з rx_tail.
// Якщо буфер повний, ISR відкидає байт. Тоді кількість відліків не зійдеться, і база дасть NAK.
static volatile uint8_t  rx_ring[RX_RING_SIZE];
static volatile uint32_t rx_head;
static volatile uint32_t rx_tail;
// Скільки разів байти губилися: буфер повний або переповнення USART (ORE). Лог бази немає,
// USART1 зайнятий логером. Лічильник читає ST-LINK, коли база дала NAK.
static volatile uint32_t rx_lost;

static void SystemClock_Config(void);
static void gpio_init(void);
static void uart_init(void);
static void Error_Handler(void);

static void led(bool on)
{
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, on ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

static void send_line(const char *line)
{
  HAL_UART_Transmit(&huart1, (const uint8_t *)line, (uint16_t)strlen(line), HAL_MAX_DELAY);
  HAL_UART_Transmit(&huart1, (const uint8_t *)"\n", 1, HAL_MAX_DELAY);
}

// Відповідь на один рядок від логера.
static void handle_line(base_rx_t *rx, const char *line, bool *reply_pending, uint32_t *hello_tick)
{
  char reply[LINE_SIZE];
  switch (base_rx_line(rx, line)) {
  case BASE_HELLO:
    *reply_pending = true;
    *hello_tick    = HAL_GetTick();
    led(true);
    break;
  case BASE_DONE:
    snprintf(reply, sizeof reply, PROTO_ACK " %" PRIu32 " %" PRIu32 " %" PRIu32, rx->checks,
             rx->received, rx->sum);
    send_line(reply);
    led(false);
    break;
  case BASE_FAIL:
    send_line(PROTO_NAK);
    led(false);
    break;
  case BASE_IGNORE:
    break;
  }
}

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  gpio_init();
  uart_init();

  base_rx_t rx;
  base_rx_init(&rx);
  char     line[LINE_SIZE];
  uint32_t len           = 0;
  bool     reply_pending = false;
  uint32_t hello_tick    = 0;

  for (;;) {
    // 1. Байти від ISR -> рядки -> протокол.
    while (rx_tail != rx_head) {
      char c  = (char)rx_ring[rx_tail];
      rx_tail = (rx_tail + 1) % RX_RING_SIZE;
      // Поки логер спить і прокидається, його TX не керований, і на лінії бувають байти
      // 0x00 і 0xFE. Без фільтра вони склеюються з наступним HELLO, і рядок не впізнається.
      // Протокол - тільки друковані ASCII, тому решту байтів база відкидає.
      if (c == '\n') {
        line[len] = '\0';
        len       = 0;
        handle_line(&rx, line, &reply_pending, &hello_tick);
      } else if (c >= ' ' && c <= '~' && len + 1 < LINE_SIZE) {
        line[len++] = c;
      }
    }

    // 2. LISTEN через BASE_REPLY_MS після HELLO. Логер у цей час спить у light sleep.
    // Символи UUUU тільки будять його. Сам рядок LISTEN іде після паузи PROTO_WAKE_GAP_MS.
    if (reply_pending && HAL_GetTick() - hello_tick >= BASE_REPLY_MS) {
      reply_pending = false;
      send_line(PROTO_WAKE);
      HAL_Delay(PROTO_WAKE_GAP_MS);
      send_line(PROTO_LISTEN);
    }

    // 3. Сон до наступного переривання. Байт, який прийшов перед WFI, обробить ISR,
    // а цикл підбере його після наступного SysTick, не пізніше ніж через 1 мс.
    __WFI();
  }
}

void SysTick_Handler(void)
{
  HAL_IncTick();
}

void USART1_IRQHandler(void)
{
  uint32_t sr = USART1->SR;
  uint8_t  c  = (uint8_t)USART1->DR;  // читання SR, потім DR скидає RXNE і ORE
  if (sr & USART_SR_ORE) {
    rx_lost++;  // байт прийшов, поки попередній ще лежав у DR
  }
  if (sr & USART_SR_RXNE) {
    uint32_t next = (rx_head + 1) % RX_RING_SIZE;
    if (next != rx_tail) {
      rx_ring[rx_head] = c;
      rx_head          = next;
    } else {
      rx_lost++;
    }
  }
}

static void SystemClock_Config(void)
{
  // HSI 16 МГц без PLL, як у ДЗ 2.8, 2.9 і 6.1-6.5.
  RCC_OscInitTypeDef osc = {0};
  osc.OscillatorType      = RCC_OSCILLATORTYPE_HSI;
  osc.HSIState            = RCC_HSI_ON;
  osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  osc.PLL.PLLState        = RCC_PLL_NONE;
  if (HAL_RCC_OscConfig(&osc) != HAL_OK) {
    Error_Handler();
  }

  RCC_ClkInitTypeDef clk = {0};
  clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 |
                  RCC_CLOCKTYPE_PCLK2;
  clk.SYSCLKSource   = RCC_SYSCLKSOURCE_HSI;
  clk.AHBCLKDivider  = RCC_SYSCLK_DIV1;
  clk.APB1CLKDivider = RCC_HCLK_DIV1;
  clk.APB2CLKDivider = RCC_HCLK_DIV1;
  if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0) != HAL_OK) {
    Error_Handler();
  }
}

static void gpio_init(void)
{
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();

  GPIO_InitTypeDef led_cfg = {0};
  led_cfg.Pin   = LED_PIN;
  led_cfg.Mode  = GPIO_MODE_OUTPUT_PP;
  led_cfg.Pull  = GPIO_NOPULL;
  led_cfg.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LED_PORT, &led_cfg);
  led(false);
}

static void uart_init(void)
{
  __HAL_RCC_USART1_CLK_ENABLE();

  // RX з підтяжкою: у deep sleep логер не керує своїм TX, і лінія без неї плаває.
  GPIO_InitTypeDef pins = {0};
  pins.Pin       = LINK_TX_PIN | LINK_RX_PIN;
  pins.Mode      = GPIO_MODE_AF_PP;
  pins.Pull      = GPIO_PULLUP;
  pins.Speed     = GPIO_SPEED_FREQ_HIGH;
  pins.Alternate = GPIO_AF7_USART1;
  HAL_GPIO_Init(LINK_PORT, &pins);

  huart1.Instance          = USART1;
  huart1.Init.BaudRate     = LINK_BAUD;
  huart1.Init.WordLength   = UART_WORDLENGTH_8B;
  huart1.Init.StopBits     = UART_STOPBITS_1;
  huart1.Init.Parity       = UART_PARITY_NONE;
  huart1.Init.Mode         = UART_MODE_TX_RX;
  huart1.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart1) != HAL_OK) {
    Error_Handler();
  }

  // Прийом через власний USART1_IRQHandler, без HAL_UART_Receive_IT.
  __HAL_UART_ENABLE_IT(&huart1, UART_IT_RXNE);
  HAL_NVIC_SetPriority(USART1_IRQn, LINK_IRQ_PRIO, 0);
  HAL_NVIC_EnableIRQ(USART1_IRQn);
}

static void Error_Handler(void)
{
  __disable_irq();
  led(true);
  while (1) {
  }
}
