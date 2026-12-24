#include <stdbool.h>
#include <stdint.h>

static uint16_t augmented_crc(unsigned int bits, uint32_t poly,
                              unsigned char const * data, int length)
{
  uint32_t const mask = (1u << bits) - 1u;
  uint32_t rem = 0u;
  for (int i = 0; i < length; ++i) {
    unsigned char b = data[i];
    for (int bit = 7; bit >= 0; --bit) {
      uint32_t msb = (rem >> (bits - 1u)) & 1u;
      rem = ((rem << 1) | ((uint32_t)(b >> bit) & 1u)) & mask;
      if (msb) rem ^= poly;
    }
  }
  return (uint16_t)rem;
}

short crc10(unsigned char const * data, int length)
{
  return (short)augmented_crc(10u, 0x08fu, data, length);
}

bool crc10_check(unsigned char const * data, int length)
{
  return augmented_crc(10u, 0x08fu, data, length) == 0u;
}

short crc13(unsigned char const * data, int length)
{
  return (short)augmented_crc(13u, 0x15d7u, data, length);
}

bool crc13_check(unsigned char const * data, int length)
{
  return augmented_crc(13u, 0x15d7u, data, length) == 0u;
}

short crc14(unsigned char const * data, int length)
{
  return (short)augmented_crc(14u, 0x2757u, data, length);
}

bool crc14_check(unsigned char const * data, int length)
{
  return augmented_crc(14u, 0x2757u, data, length) == 0u;
}
