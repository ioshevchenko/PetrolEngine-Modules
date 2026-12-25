#pragma once

#include "VoiceBackend.hpp"
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace network::steam {

    // Steam voice chat ("voip handler"). Main-thread only.
    // Receivers are keyed by the Lua receiver id (peer:id()); each carries the remote peer's
    // SteamID64 used for the transport. Capture/decode/output come from injected backends.
    class VoipHandler {
    public:
        static constexpr size_t kCaptureBufferBytes = 1024;     // native GetVoice buffer
        static constexpr size_t kMaxCompressedBytes = 32767;    // signed16 count in native send
        static constexpr size_t kMaxDecodedSamples = 48000;     // 1 s mono at 48 kHz
        static constexpr size_t kMaxQueuedFrames = 16;          // per receiver, drop oldest
        static constexpr size_t kMaxDeviceSamples = 48000 * 2;  // per receiver device queue
        static constexpr uint8_t kPacketType = 0x19;            // SteamVoicePacket

        // Empty backends are created lazily from the factories on open() (the singleton).
        explicit VoipHandler(std::shared_ptr<IVoiceBackend> backend = {},
                             std::shared_ptr<IVoicePlayback> playback = {});
        ~VoipHandler();
        VoipHandler(const VoipHandler&) = delete;
        VoipHandler& operator=(const VoipHandler&) = delete;

        void open();
        void close();
        [[nodiscard]] bool isOpen() const { return m_open; }
        void startRecording();
        void stopRecording();
        [[nodiscard]] bool isRecording() const { return m_recording; }
        void update();

        // `peer` is the remote SteamID64 (0 is rejected). Fails when closed or if either id is
        // already registered.
        bool addReceiver(int receiverId, uint64_t peer, bool muted = false);
        void removeReceiver(int receiverId);
        void muteVoiceReceiver(int receiverId, bool muted);
        [[nodiscard]] bool isVoiceReceiverMuted(int receiverId) const;
        void setVoiceReceiverVolume(int receiverId, float volume);
        [[nodiscard]] float voiceReceiverVolume(int receiverId) const;
        void setOutVolume(float volume);
        [[nodiscard]] float outVolume() const { return m_outVolume; }
        // Every registered receiver id -> played-this-update flag (false included).
        [[nodiscard]] std::map<int, bool> voiceReceiversPlaying() const;

        // Receives the complete sub-packet ([0x19][u16 len LE][bytes]) and the peer SteamID64.
        using SendFunction = std::function<bool(uint64_t peer, std::span<const uint8_t> packet)>;
        void setSendFunction(SendFunction f) { m_send = std::move(f); }
        void clearTransport() { m_send = nullptr; }

        // Incoming 0x19 payload (after the type byte: [u16 len][bytes]) from `peer`.
        bool receiveVoice(uint64_t peer, std::span<const uint8_t> payload);

        // [0x19][u16 len LE][bytes]; empty if bytes is empty or longer than kMaxCompressedBytes.
        static std::vector<uint8_t> buildPacket(std::span<const uint8_t> compressed);

    private:
        struct Receiver {
            uint64_t peer = 0;
            bool muted = false;
            bool playing = false;
            bool removed = false; // deferred removal while update() is running
            float volume = 1.f;
            std::deque<std::vector<int16_t>> frames;
        };

        Receiver* find(int id);
        const Receiver* find(int id) const;
        float gain(const Receiver& r) const;
        void ensureBackends();
        void captureAndSend();
        void servicePlayback();
        void drainRemoved();
        void eraseReceiver(std::unordered_map<int, Receiver>::iterator it);

        std::shared_ptr<IVoiceBackend> m_backend;
        std::shared_ptr<IVoicePlayback> m_playback;
        std::unordered_map<int, Receiver> m_receivers;
        std::unordered_map<uint64_t, int> m_peerToReceiver;
        SendFunction m_send;
        bool m_open = false;
        bool m_recording = false;
        bool m_draining = false; // after stop: keep calling capture until NotRecording
        bool m_playbackOpen = false;
        bool m_updating = false;
        uint32_t m_epoch = 0; // bumped by close() so re-entrant callers can detect it
        float m_outVolume = 1.f;
    };

    VoipHandler& voipHandler();
}
