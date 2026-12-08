// ABOUTME: A device opened on first use, once: raylib's audio device in the browser costs the main thread a ScriptProcessorNode callback
// ABOUTME: every 21 ms for as long as it is open, so it is opened only when something that needs it (the narrator, a fallback) plays.
#pragma once

#include <functional>
#include <mutex>
#include <utility>

namespace wotm::lazydevice
{
class Lazy
{
  public:
    // `open` returns whether the device is ready; `ready` says whether it already is (something else may have opened it)
    Lazy(std::function<bool()> open, std::function<bool()> ready) : m_open(std::move(open)), m_ready(std::move(ready)) {}

    // The device is ready: opened now, the first time this is asked. A device that failed to open is not tried again.
    bool ensure()
    {
        std::lock_guard<std::mutex> lock(m_mutex);   // a caller that comes while another is opening waits for it
        if (m_ready())
            return true;
        if (m_tried)
            return false;
        m_tried = true;
        return m_open() && m_ready();
    }
    bool opened()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_tried;
    }

  private:
    std::function<bool()> m_open, m_ready;
    std::mutex m_mutex;
    bool m_tried = false;
};
} // namespace wotm::lazydevice
