#include "VoiceBackend.hpp"
#include <steam_api.h>
#include <SDL3/SDL.h>
#include <algorithm>
#include <unordered_map>

namespace network::steam {

    namespace {
        // ISteamUser voice (native: slots StartVoiceRecording 0x1C, Stop 0x20, GetAvailableVoice
        // 0x24, GetVoice 0x28 on x86). Only constructed/used by the game, never by tests.
        class SteamVoiceBackend final : public IVoiceBackend {
        public:
            bool startRecording() override {
                ISteamUser* u = SteamUser();
                if (!u) return false;
                u->StartVoiceRecording();
                return true;
            }
            void stopRecording() override {
                if (ISteamUser* u = SteamUser()) u->StopVoiceRecording();
            }
            VoiceCaptureResult capture(std::vector<uint8_t>& out, size_t maxBytes) override {
                ISteamUser* u = SteamUser();
                if (!u) return VoiceCaptureResult::Unavailable;
                uint32 available = 0;
                const EVoiceResult avail = u->GetAvailableVoice(&available, nullptr, 0);
                if (avail == k_EVoiceResultNotRecording) return VoiceCaptureResult::NotRecording;
                if (avail == k_EVoiceResultNoData) return VoiceCaptureResult::NoData;
                if (avail != k_EVoiceResultOK) return VoiceCaptureResult::Error;
                if (available == 0) return VoiceCaptureResult::NoData;
                out.assign(maxBytes, 0);
                uint32 written = 0;
                const EVoiceResult got = u->GetVoice(true, out.data(), static_cast<uint32>(maxBytes), &written,
                                                     false, nullptr, 0, nullptr, 0);
                if (got == k_EVoiceResultNotRecording) return VoiceCaptureResult::NotRecording;
                if (got != k_EVoiceResultOK || written == 0 || written > maxBytes) {
                    out.clear();
                    return got == k_EVoiceResultNoData || got == k_EVoiceResultOK ? VoiceCaptureResult::NoData
                                                                                 : VoiceCaptureResult::Error;
                }
                out.resize(written);
                return VoiceCaptureResult::Data;
            }
            uint32_t sampleRate() const override {
                ISteamUser* u = SteamUser();
                const uint32_t rate = u ? u->GetVoiceOptimalSampleRate() : 0;
                return std::clamp<uint32_t>(rate ? rate : 24000, 11025, 48000);
            }
            bool decompress(std::span<const uint8_t> compressed, std::vector<int16_t>& pcm,
                            uint32_t rate, size_t maxSamples) override {
                ISteamUser* u = SteamUser();
                if (!u || compressed.empty()) return false;
                size_t bytes = std::min<size_t>(maxSamples * 2, 22050 * 2);
                for (int attempt = 0; attempt < 2; ++attempt) {
                    pcm.assign(bytes / 2, 0);
                    uint32 written = 0;
                    const EVoiceResult r = u->DecompressVoice(compressed.data(), static_cast<uint32>(compressed.size()),
                                                              pcm.data(), static_cast<uint32>(bytes), &written, rate);
                    if (r == k_EVoiceResultOK) {
                        if (written == 0 || (written & 1) || written > bytes) return false;
                        pcm.resize(written / 2);
                        return true;
                    }
                    // BufferTooSmall reports the required size in `written`.
                    if (r != k_EVoiceResultBufferTooSmall || written == 0 || written > maxSamples * 2) return false;
                    bytes = written;
                }
                return false;
            }
        };

        // One SDL3 logical device; one audio stream per receiver (mono S16 at the sender's rate),
        // mixed by SDL. Replaces native waveOut headers.
        class SdlVoicePlayback final : public IVoicePlayback {
        public:
            ~SdlVoicePlayback() override { close(); }

            bool open() override {
                if (m_device) return true;
                if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return false;
                m_device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
                if (!m_device) {
                    SDL_QuitSubSystem(SDL_INIT_AUDIO);
                    return false;
                }
                SDL_ResumeAudioDevice(m_device);
                return true;
            }

            void close() override {
                if (!m_device) return;
                for (auto& [key, s] : m_streams) SDL_DestroyAudioStream(s.stream);
                m_streams.clear();
                SDL_CloseAudioDevice(m_device);
                m_device = 0;
                SDL_QuitSubSystem(SDL_INIT_AUDIO);
            }

            bool enqueue(uint64_t key, std::span<const int16_t> pcm, uint32_t rate, float gain,
                         size_t maxQueuedSamples) override {
                if (!m_device || pcm.empty()) return false;
                Stream* s = stream(key, rate, gain);
                if (!s) return false;
                const size_t queued = static_cast<size_t>(std::max(0, SDL_GetAudioStreamQueued(s->stream)));
                // SDL cannot drop only the oldest samples; bound latency by discarding the backlog.
                if (queued + pcm.size() * sizeof(int16_t) > maxQueuedSamples * sizeof(int16_t))
                    SDL_ClearAudioStream(s->stream);
                return SDL_PutAudioStreamData(s->stream, pcm.data(), static_cast<int>(pcm.size() * sizeof(int16_t)));
            }

            void flush(uint64_t key) override {
                if (const auto it = m_streams.find(key); it != m_streams.end()) SDL_ClearAudioStream(it->second.stream);
            }

            void remove(uint64_t key) override {
                const auto it = m_streams.find(key);
                if (it == m_streams.end()) return;
                SDL_DestroyAudioStream(it->second.stream);
                m_streams.erase(it);
            }

            void setGain(uint64_t key, float gain) override {
                if (const auto it = m_streams.find(key); it != m_streams.end()) SDL_SetAudioStreamGain(it->second.stream, gain);
            }

        private:
            struct Stream { SDL_AudioStream* stream = nullptr; uint32_t rate = 0; };

            Stream* stream(uint64_t key, uint32_t rate, float gain) {
                auto it = m_streams.find(key);
                if (it == m_streams.end()) {
                    SDL_AudioSpec src{SDL_AUDIO_S16, 1, static_cast<int>(rate)};
                    SDL_AudioSpec dst{};
                    int frames = 0;
                    if (!SDL_GetAudioDeviceFormat(m_device, &dst, &frames)) return nullptr;
                    SDL_AudioStream* st = SDL_CreateAudioStream(&src, &dst);
                    if (!st) return nullptr;
                    if (!SDL_BindAudioStream(m_device, st)) { SDL_DestroyAudioStream(st); return nullptr; }
                    it = m_streams.emplace(key, Stream{st, rate}).first;
                } else if (it->second.rate != rate) {
                    SDL_AudioSpec src{SDL_AUDIO_S16, 1, static_cast<int>(rate)};
                    if (SDL_SetAudioStreamFormat(it->second.stream, &src, nullptr)) it->second.rate = rate;
                }
                SDL_SetAudioStreamGain(it->second.stream, gain);
                return &it->second;
            }

            SDL_AudioDeviceID m_device = 0;
            std::unordered_map<uint64_t, Stream> m_streams;
        };
    }

    std::shared_ptr<IVoiceBackend> makeSteamVoiceBackend() { return std::make_shared<SteamVoiceBackend>(); }
    std::shared_ptr<IVoicePlayback> makeSdlVoicePlayback() { return std::make_shared<SdlVoicePlayback>(); }
}
