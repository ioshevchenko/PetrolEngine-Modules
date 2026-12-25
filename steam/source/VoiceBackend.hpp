#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace network::steam {
    enum class VoiceCaptureResult { Data, NoData, NotRecording, Unavailable, Error };

    // Capture/decode and output are separate so tests and headless users never
    // need Steam initialization, a microphone, or an audio device.
    class IVoiceBackend {
    public:
        virtual ~IVoiceBackend() = default;
        virtual bool startRecording() = 0;
        virtual void stopRecording() = 0;
        // GetAvailableVoice + compressed-only GetVoice into at most maxBytes (native: 1024).
        virtual VoiceCaptureResult capture(std::vector<uint8_t>& compressed, size_t maxBytes) = 0;
        // GetVoiceOptimalSampleRate (the decoder accepts 11025..48000).
        virtual uint32_t sampleRate() const = 0;
        // DecompressVoice to mono signed-16 PCM; false on error or if more than maxSamples.
        virtual bool decompress(std::span<const uint8_t> compressed,
                                std::vector<int16_t>& pcm, uint32_t sampleRate,
                                size_t maxSamples) = 0;
    };

    // Per-receiver output. `key` is the Lua receiver id (not the peer SteamID64).
    class IVoicePlayback {
    public:
        virtual ~IVoicePlayback() = default;
        virtual bool open() = 0;
        virtual void close() = 0;
        // The implementation copies samples and bounds its device queue (drops the
        // backlog rather than growing). Returns true when the data was accepted.
        virtual bool enqueue(uint64_t key, std::span<const int16_t> pcm,
                             uint32_t sampleRate, float gain, size_t maxQueuedSamples) = 0;
        // Discard queued-but-unplayed audio for the receiver (mute).
        virtual void flush(uint64_t key) = 0;
        virtual void remove(uint64_t key) = 0;
        virtual void setGain(uint64_t key, float gain) = 0;
    };

    // Defined in VoiceBackend.cpp. Neither touches Steam / SDL until used.
    std::shared_ptr<IVoiceBackend> makeSteamVoiceBackend();
    std::shared_ptr<IVoicePlayback> makeSdlVoicePlayback();
}
