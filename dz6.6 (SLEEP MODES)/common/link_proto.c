#include "link_proto.h"

#include <string.h>

// Число з цифр від *p. Значення до UINT32_MAX. *p зсувається за останню цифру.
static bool read_number(const char **p, uint32_t *out)
{
  const char *s = *p;
  uint64_t    v = 0;
  while (*s >= '0' && *s <= '9') {
    v = v * 10 + (uint64_t)(*s - '0');
    if (v > UINT32_MAX) {
      return false;
    }
    s++;
  }
  if (s == *p) {
    return false;  // жодної цифри
  }
  *out = (uint32_t)v;
  *p   = s;
  return true;
}

// Поле рядка: один пробіл, потім число.
static bool read_field(const char **p, uint32_t *out)
{
  if (**p != ' ') {
    return false;
  }
  (*p)++;
  return read_number(p, out);
}

// true, якщо line починається словом word. *rest - текст після слова.
static bool starts_with(const char *line, const char *word, const char **rest)
{
  size_t n = strlen(word);
  if (strncmp(line, word, n) != 0) {
    return false;
  }
  *rest = line + n;
  return true;
}

void base_rx_init(base_rx_t *rx)
{
  rx->in_data  = false;
  rx->checks   = 0;
  rx->expected = 0;
  rx->received = 0;
  rx->sum      = 0;
}

base_event_t base_rx_line(base_rx_t *rx, const char *line)
{
  const char *p = line;

  if (strcmp(line, PROTO_HELLO) == 0) {
    base_rx_init(rx);
    return BASE_HELLO;
  }
  if (starts_with(line, PROTO_DATA, &p)) {
    base_rx_init(rx);
    if (read_field(&p, &rx->checks) && read_field(&p, &rx->expected) && *p == '\0') {
      rx->in_data = true;
      return BASE_IGNORE;
    }
    return BASE_FAIL;
  }
  if (!rx->in_data) {
    return BASE_IGNORE;  // шум на лінії між сесіями
  }
  if (strcmp(line, PROTO_END) == 0) {
    rx->in_data = false;
    return rx->received == rx->expected ? BASE_DONE : BASE_FAIL;
  }

  // Рядок усередині DATA ... END - один відлік у мВ.
  uint32_t mv = 0;
  if (read_number(&p, &mv) && *p == '\0' && mv <= UINT16_MAX && rx->received < rx->expected) {
    rx->received++;
    rx->sum += mv;
    return BASE_IGNORE;
  }
  rx->in_data = false;  // дані зіпсовані: решту сесії база ігнорує
  return BASE_FAIL;
}

bool proto_parse_ack(const char *line, uint32_t *checks, uint32_t *count, uint32_t *sum)
{
  const char *p = line;
  return starts_with(line, PROTO_ACK, &p) && read_field(&p, checks) && read_field(&p, count) &&
         read_field(&p, sum) && *p == '\0';
}
