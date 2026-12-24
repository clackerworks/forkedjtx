#ifndef AUDIODEVICE_HPP__
#define AUDIODEVICE_HPP__

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>

// Pure C++17 abstract base class for PCM audio sinks/sources (zero Qt).
class AudioDevice
{
public:
  enum Channel { Mono = 0, Left = 1, Right = 2, Both = 3 };
  enum OpenMode { NotOpen = 0, ReadOnly = 1, WriteOnly = 2, ReadWrite = 3 };

  virtual ~AudioDevice() = default;

  static char const * toString(Channel c)
  {
    return Mono == c ? "Mono" : Left == c ? "Left" : Right == c ? "Right" : "Both";
  }

  static Channel fromString(std::string const& str)
  {
    size_t b = 0, e = str.size();
    while (b < e && std::isspace(static_cast<unsigned char>(str[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(str[e - 1]))) --e;
    std::string s = str.substr(b, e - b);
    for (char & c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s == "both" ? Both : s == "right" ? Right : s == "left" ? Left : Mono;
  }

  bool initialize(OpenMode mode, Channel channel);
  virtual void close() { m_mode = NotOpen; }
  virtual bool reset() { return isOpen(); }

  bool isOpen() const { return m_mode != NotOpen; }
  OpenMode openMode() const { return m_mode; }

  size_t bytesPerFrame() const { return sizeof(int16_t) * (Mono == m_channel ? 1u : 2u); }
  Channel channel() const { return m_channel; }

  int64_t read(char * data, int64_t maxSize)
  {
    if (!isOpen() || !(m_mode & ReadOnly)) return -1;
    return readData(data, maxSize);
  }

  int64_t write(char const * data, int64_t maxSize)
  {
    if (!isOpen() || !(m_mode & WriteOnly)) return -1;
    return writeData(data, maxSize);
  }

protected:
  AudioDevice() = default;

  virtual int64_t readData(char * data, int64_t maxSize) = 0;
  virtual int64_t writeData(char const * data, int64_t maxSize) = 0;

  void store(char const * source, size_t numFrames, int16_t * dest)
  {
    int16_t const * begin = reinterpret_cast<int16_t const *>(source);
    size_t stride = bytesPerFrame() / sizeof(int16_t);
    for (int16_t const * i = begin; i != begin + numFrames * stride; i += stride) {
      switch (m_channel) {
      case Mono:
        *dest++ = *i;
        break;
      case Right:
        *dest++ = *(i + 1);
        break;
      case Both:
      case Left:
        *dest++ = *i;
        break;
      }
    }
  }

  int16_t * load(int16_t const sample, int16_t * dest)
  {
    switch (m_channel) {
    case Mono:
      *dest++ = sample;
      break;
    case Left:
      *dest++ = sample;
      *dest++ = 0;
      break;
    case Right:
      *dest++ = 0;
      *dest++ = sample;
      break;
    case Both:
      *dest++ = sample;
      *dest++ = sample;
      break;
    }
    return dest;
  }

private:
  OpenMode m_mode {NotOpen};
  Channel m_channel {Mono};
};

#endif
