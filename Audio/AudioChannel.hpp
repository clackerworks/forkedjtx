#ifndef FORKEDJTX_AUDIO_CHANNEL_HPP_
#define FORKEDJTX_AUDIO_CHANNEL_HPP_

#include <cctype>
#include <string>

enum class AudioChannel { Mono = 0, Left = 1, Right = 2, Both = 3 };

inline char const * audio_channel_to_string(AudioChannel c)
{
  switch (c) {
  case AudioChannel::Left:  return "Left";
  case AudioChannel::Right: return "Right";
  case AudioChannel::Both:  return "Both";
  default:                  return "Mono";
  }
}

inline AudioChannel audio_channel_from_string(std::string const& str)
{
  size_t b = 0, e = str.size();
  while (b < e && std::isspace(static_cast<unsigned char>(str[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(str[e - 1]))) --e;
  std::string s = str.substr(b, e - b);
  for (char & c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (s == "both")  return AudioChannel::Both;
  if (s == "right") return AudioChannel::Right;
  if (s == "left")  return AudioChannel::Left;
  return AudioChannel::Mono;
}

#endif
