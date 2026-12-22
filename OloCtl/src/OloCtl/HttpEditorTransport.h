#pragma once

// IEditorTransport over the editor's Streamable-HTTP endpoint (cpp-httplib).

#include "OloCtl/RelaySession.h"

#include <memory>

namespace OloCtl
{
    class HttpEditorTransport final : public IEditorTransport
    {
      public:
        HttpEditorTransport();
        ~HttpEditorTransport() override;

        [[nodiscard]] EditorReply Post(const EditorRequest& request, const NotificationSink& onNotification) override;
        void Listen(const EditorRequest& request, const NotificationSink& onNotification,
                    const std::atomic<bool>& stop) override;
        void Abort() override;

      private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
} // namespace OloCtl
