#pragma once

namespace network::rpc {

    // Throttle for pumping the network from inside a synchronous level load (the engine runs the
    // whole new setup's init in one frame). The original keeps links alive while loading via
    // Network::update's reduced path; we get the same by pumping from asset
    // reads, but only while set_loading_state is on — deliveries are held then, so no Lua handler
    // can run in the middle of init.
    class LoadingKeepalive {
    public:
        explicit LoadingKeepalive(double interval) : m_interval(interval) {}

        bool shouldPump(double now, bool loading) {
            if (!loading) return false;
            if (m_last >= 0.0 && now - m_last < m_interval) return false;
            m_last = now;
            return true;
        }

    private:
        double m_interval;
        double m_last = -1.0;
    };

}
