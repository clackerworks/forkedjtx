#include "AudioDevice.hpp"

bool AudioDevice::initialize(OpenMode mode, Channel channel)
{
  m_channel = channel;
  m_mode = mode;
  return isOpen();
}
