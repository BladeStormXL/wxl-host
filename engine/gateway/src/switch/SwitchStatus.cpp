// The switch session's answers to the terminal (SwitchStatus.hpp).

#include "switch/SwitchStatus.hpp"

#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/protocol/Protocol.gen.hpp"

namespace wxl::host::gateway::sw
{
    void SwitchStatus::Post(SwitchState state, std::string_view text)
    {
        protocol::GxSwitchStatus st{};
        st.state = static_cast<uint32_t>(state);
        PostWithText(m_link, st, text);
    }

    void SwitchStatus::Fail(std::string_view what, std::string_view why)
    {
        foundation::Log::Info("host: gx switch: {} ({})", what, why);
        Post(SwitchState::failed, why);
    }
}
