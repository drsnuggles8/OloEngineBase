#pragma once

// Splits a text/event-stream body into the `data` of each event, however the bytes
// are chunked. Fields other than `data` (id, event, retry) and comments carry
// nothing the relay forwards.

#include <functional>
#include <string>
#include <string_view>

namespace OloCtl
{
    class SseDecoder
    {
      public:
        void Feed(std::string_view bytes, const std::function<void(const std::string& data)>& onEvent)
        {
            m_Buffer.append(bytes);
            std::size_t start = 0;
            for (std::size_t end = m_Buffer.find('\n', start); end != std::string::npos; end = m_Buffer.find('\n', start))
            {
                std::string_view line(m_Buffer.data() + start, end - start);
                if (!line.empty() && line.back() == '\r')
                    line.remove_suffix(1);
                start = end + 1;
                if (line.empty())
                {
                    if (m_HasData)
                        onEvent(m_Data);
                    m_Data.clear();
                    m_HasData = false;
                }
                else if (line.starts_with("data:"))
                {
                    line.remove_prefix(5);
                    if (line.starts_with(' '))
                        line.remove_prefix(1);
                    if (m_HasData)
                        m_Data += '\n';
                    m_Data += line;
                    m_HasData = true;
                }
            }
            m_Buffer.erase(0, start);
        }

      private:
        std::string m_Buffer;
        std::string m_Data;
        bool m_HasData = false;
    };
} // namespace OloCtl
