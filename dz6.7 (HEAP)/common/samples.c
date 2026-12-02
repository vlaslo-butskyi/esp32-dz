#include "samples.h"

void samples_init(samples_t *s, float *storage, uint32_t capacity)
{
  s->data = storage;
  s->capacity = capacity;
  s->count = 0;
  s->dropped = 0;
}

bool samples_add(samples_t *s, float value)
{
  if (s->count >= s->capacity) {
    s->dropped++;
    return false;
  }
  s->data[s->count] = value;
  s->count++;
  return true;
}

samples_stats_t samples_take(samples_t *s)
{
  samples_stats_t st = {.count = s->count, .dropped = s->dropped, .avg = 0.0f, .min = 0.0f, .max = 0.0f};
  if (s->count > 0U) {
    // min і max починаються з першого виміру, а не з «1000 / -1000»: так межі не обмежують значення.
    float sum = s->data[0];
    st.min = s->data[0];
    st.max = s->data[0];
    for (uint32_t i = 1; i < s->count; i++) {
      const float v = s->data[i];
      sum += v;
      if (v < st.min) {
        st.min = v;
      }
      if (v > st.max) {
        st.max = v;
      }
    }
    st.avg = sum / (float)s->count;
  }
  s->count = 0;
  s->dropped = 0;
  return st;
}
