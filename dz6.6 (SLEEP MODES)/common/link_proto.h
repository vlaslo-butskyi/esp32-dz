// Протокол логер (ESP32-S3) <-> база (STM32), ДЗ 6.6. Рядки ASCII, кінець рядка '\n'.
// Тут немає UART: рядок передає виклик. Логер і база збирають цей самий файл.
//
//   логер -> база   HELLO
//   база  -> логер  UUUU            будить логер з light sleep, сам рядок губиться
//   база  -> логер  LISTEN          через PROTO_WAKE_GAP_MS після UUUU
//   логер -> база   DATA <checks> <count>
//   логер -> база   <мВ>            count рядків, по одному відліку
//   логер -> база   END
//   база  -> логер  ACK <checks> <count> <sum>   або NAK, якщо дані не зійшлися
#ifndef DZ66_LINK_PROTO_H
#define DZ66_LINK_PROTO_H

#include <stdbool.h>
#include <stdint.h>

#define PROTO_HELLO  "HELLO"
#define PROTO_WAKE   "UUUU"  // 'U' = 0x55: 4 спади на символ, вистачає порогу пробудження UART
#define PROTO_LISTEN "LISTEN"
#define PROTO_DATA   "DATA"
#define PROTO_END    "END"
#define PROTO_ACK    "ACK"
#define PROTO_NAK    "NAK"

// Логер прокидається з light sleep за 1-2 мс. Пауза дає UART логера час запрацювати.
#define PROTO_WAKE_GAP_MS UINT32_C(20)

// ---------------------------------------------------------------------------
// База: приймає рядки по одному.
// ---------------------------------------------------------------------------
typedef struct {
  bool     in_data;   // між DATA і END
  uint32_t checks;    // з рядка DATA
  uint32_t expected;  // count з рядка DATA
  uint32_t received;  // скільки відліків прийшло
  uint32_t sum;       // сума відліків, переповнення за модулем 2^32
} base_rx_t;

typedef enum {
  BASE_IGNORE,  // рядок не потребує відповіді (відлік, шум на лінії)
  BASE_HELLO,   // відповісти UUUU і LISTEN
  BASE_DONE,    // END, кількість зійшлася: відповісти ACK
  BASE_FAIL,    // END з іншою кількістю або сміття в даних: відповісти NAK
} base_event_t;

void         base_rx_init(base_rx_t *rx);
base_event_t base_rx_line(base_rx_t *rx, const char *line);

// ---------------------------------------------------------------------------
// Логер: розбирає відповідь бази.
// ---------------------------------------------------------------------------
// true - рядок має вигляд «ACK <checks> <count> <sum>».
bool proto_parse_ack(const char *line, uint32_t *checks, uint32_t *count, uint32_t *sum);

#endif
