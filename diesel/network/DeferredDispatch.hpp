#pragma once
#include <deque>
#include <functional>
#include <cstdint>
#include <algorithm>

namespace network::rpc {

    // Delivery gate for Network:set_loading_state. While loading, Network::update takes the
    // reduced path: connections still ack and resend, but nothing reaches Lua: deliveries are
    // held and run in arrival order once loading ends. Outside loading a post runs immediately.
    class DeferredDispatch {
    public:
        bool post(std::function<void()> fn, size_t bytes = 128, uint64_t peer = 0) {
            if (m_loading || m_flushing) {
                if (m_held.size() >= 4096 || bytes > 16 * 1024 * 1024 - m_bytes) return false;
                m_bytes += bytes;
                m_held.push_back({std::move(fn), bytes, peer});
                return true;
            }
            fn();
            return true;
        }

        void setLoading(bool loading) {
            m_loading = loading;
            if (m_loading || m_flushing) return;
            // A delivery run here may post more; m_flushing queues those behind the held ones.
            m_flushing = true;
            while (!m_loading && !m_held.empty()) {
                auto item = std::move(m_held.front());
                m_bytes -= item.bytes;
                m_held.pop_front();
                item.fn();
            }
            m_flushing = false;
        }

        [[nodiscard]] bool loading() const { return m_loading; }
        void clear() { m_held.clear(); m_bytes = 0; m_loading = false; }
        void discardPeer(uint64_t peer) {
            std::erase_if(m_held, [&](const Item& item) {
                if (item.peer != peer) return false;
                m_bytes -= item.bytes;
                return true;
            });
        }

    private:
        struct Item { std::function<void()> fn; size_t bytes; uint64_t peer; };
        std::deque<Item> m_held;
        size_t m_bytes = 0;
        bool m_loading = false;
        bool m_flushing = false;
    };

}
