#include "VoipHandler.hpp"
#include <algorithm>
#include <cmath>

namespace network::steam {

    namespace {
        float normalizeVolume(float v) {
            if (!std::isfinite(v)) return 0.f;
            return std::clamp(v, 0.f, 1.f);
        }
        uint64_t keyOf(int id) { return static_cast<uint64_t>(static_cast<uint32_t>(id)); }
    }

    VoipHandler::VoipHandler(std::shared_ptr<IVoiceBackend> backend, std::shared_ptr<IVoicePlayback> playback)
        : m_backend(std::move(backend)), m_playback(std::move(playback)) {}

    VoipHandler::~VoipHandler() {
        if (m_open) close();
    }

    VoipHandler::Receiver* VoipHandler::find(int id) {
        const auto it = m_receivers.find(id);
        return it == m_receivers.end() || it->second.removed ? nullptr : &it->second;
    }
    const VoipHandler::Receiver* VoipHandler::find(int id) const {
        const auto it = m_receivers.find(id);
        return it == m_receivers.end() || it->second.removed ? nullptr : &it->second;
    }

    float VoipHandler::gain(const Receiver& r) const { return m_outVolume * r.volume; }

    void VoipHandler::ensureBackends() {
        if (!m_backend) m_backend = makeSteamVoiceBackend();
        if (!m_playback) m_playback = makeSdlVoicePlayback();
    }

    void VoipHandler::open() {
        if (m_open) return;
        ensureBackends();
        // No output device is not fatal: capture/send still work (receive is dropped).
        m_playbackOpen = m_playback && m_playback->open();
        m_open = true;
    }

    void VoipHandler::close() {
        if (!m_open) return;
        ++m_epoch;
        // Native: snapshot receivers, remove them, drain buffers, close devices, clear open.
        // Everything is synchronous here (streams are destroyed, no waveOut polling).
        if ((m_recording || m_draining) && m_backend) m_backend->stopRecording();
        m_recording = false;
        m_draining = false;
        if (m_playback && m_playbackOpen) {
            for (const auto& [id, r] : m_receivers) m_playback->remove(keyOf(id));
            m_playback->close();
        }
        m_receivers.clear();
        m_peerToReceiver.clear();
        m_playbackOpen = false;
        m_open = false;
    }

    void VoipHandler::startRecording() {
        if (!m_open || !m_backend) return; // native: requires the open byte
        if (m_backend->startRecording()) {
            m_recording = true;
            m_draining = false;
        }
    }

    void VoipHandler::stopRecording() {
        if (!m_open || !m_backend) return;
        m_backend->stopRecording();
        // SDK: keep calling GetVoice after Stop until it reports NotRecording.
        if (m_recording) m_draining = true;
        m_recording = false;
    }

    bool VoipHandler::addReceiver(int receiverId, uint64_t peer, bool muted) {
        if (!m_open || peer == 0) return false;
        // A receiver pending deferred removal no longer exists: finish it first.
        if (const auto stale = m_receivers.find(receiverId); stale != m_receivers.end() && stale->second.removed)
            eraseReceiver(stale);
        if (m_receivers.contains(receiverId) || m_peerToReceiver.contains(peer)) return false;
        Receiver r;
        r.peer = peer;
        r.muted = muted;
        m_receivers.emplace(receiverId, std::move(r));
        m_peerToReceiver.emplace(peer, receiverId);
        return true;
    }

    void VoipHandler::eraseReceiver(std::unordered_map<int, Receiver>::iterator it) {
        const int id = it->first;
        const auto peerIt = m_peerToReceiver.find(it->second.peer);
        if (peerIt != m_peerToReceiver.end() && peerIt->second == id) m_peerToReceiver.erase(peerIt);
        m_receivers.erase(it);
        if (m_playback && m_playbackOpen) m_playback->remove(keyOf(id));
    }

    void VoipHandler::removeReceiver(int receiverId) {
        const auto it = m_receivers.find(receiverId);
        if (it == m_receivers.end() || it->second.removed) return;
        if (m_updating) {
            // Native defers the free until the buffers are no longer in flight.
            it->second.removed = true;
            it->second.frames.clear();
            const auto peerIt = m_peerToReceiver.find(it->second.peer);
            if (peerIt != m_peerToReceiver.end() && peerIt->second == receiverId) m_peerToReceiver.erase(peerIt);
            return;
        }
        eraseReceiver(it);
    }

    void VoipHandler::muteVoiceReceiver(int receiverId, bool muted) {
        Receiver* r = find(receiverId);
        if (!r) return;
        r->muted = muted;
        if (muted) {
            r->frames.clear();
            r->playing = false;
            if (m_playback && m_playbackOpen) m_playback->flush(keyOf(receiverId));
        }
    }

    bool VoipHandler::isVoiceReceiverMuted(int receiverId) const {
        const Receiver* r = find(receiverId);
        return r && r->muted;
    }

    void VoipHandler::setVoiceReceiverVolume(int receiverId, float volume) {
        Receiver* r = find(receiverId);
        if (!r) return;
        r->volume = normalizeVolume(volume);
        if (m_playback && m_playbackOpen) m_playback->setGain(keyOf(receiverId), gain(*r));
    }

    float VoipHandler::voiceReceiverVolume(int receiverId) const {
        const Receiver* r = find(receiverId);
        return r ? r->volume : 0.f;
    }

    void VoipHandler::setOutVolume(float volume) {
        m_outVolume = normalizeVolume(volume);
        if (!m_playback || !m_playbackOpen) return;
        for (const auto& [id, r] : m_receivers)
            if (!r.removed) m_playback->setGain(keyOf(id), gain(r));
    }

    std::map<int, bool> VoipHandler::voiceReceiversPlaying() const {
        std::map<int, bool> out;
        for (const auto& [id, r] : m_receivers)
            if (!r.removed) out.emplace(id, r.playing);
        return out;
    }

    std::vector<uint8_t> VoipHandler::buildPacket(std::span<const uint8_t> compressed) {
        if (compressed.empty() || compressed.size() > kMaxCompressedBytes) return {};
        std::vector<uint8_t> out;
        out.reserve(3 + compressed.size());
        out.push_back(kPacketType);
        out.push_back(static_cast<uint8_t>(compressed.size() & 0xFF));
        out.push_back(static_cast<uint8_t>(compressed.size() >> 8));
        out.insert(out.end(), compressed.begin(), compressed.end());
        return out;
    }

    bool VoipHandler::receiveVoice(uint64_t peer, std::span<const uint8_t> payload) {
        if (!m_open || !m_playbackOpen || !m_backend || payload.size() < 3) return false;
        const size_t len = payload[0] | (static_cast<size_t>(payload[1]) << 8);
        if (len == 0 || len > kMaxCompressedBytes || payload.size() != len + 2) return false;
        const auto peerIt = m_peerToReceiver.find(peer);
        if (peerIt == m_peerToReceiver.end()) return false;
        Receiver* r = find(peerIt->second);
        if (!r || r->muted) return false;
        const uint32_t rate = std::clamp<uint32_t>(m_backend->sampleRate(), 11025, 48000);
        std::vector<int16_t> pcm;
        if (!m_backend->decompress(payload.subspan(2), pcm, rate, kMaxDecodedSamples) ||
            pcm.empty() || pcm.size() > kMaxDecodedSamples)
            return false;
        r->frames.push_back(std::move(pcm));
        while (r->frames.size() > kMaxQueuedFrames) r->frames.pop_front(); // drop oldest
        return true;
    }

    void VoipHandler::captureAndSend() {
        if (!m_backend || !(m_recording || m_draining)) return;
        std::vector<uint8_t> bytes;
        const auto result = m_backend->capture(bytes, kCaptureBufferBytes);
        if (result == VoiceCaptureResult::NotRecording) {
            m_draining = false;
            return;
        }
        if (result != VoiceCaptureResult::Data || bytes.empty() || bytes.size() > kCaptureBufferBytes) return;
        const auto packet = buildPacket(bytes);
        if (packet.empty() || !m_send) return;
        // Same packet to every registered receiver. A callee may remove receivers or close().
        std::vector<std::pair<int, uint64_t>> targets;
        targets.reserve(m_receivers.size());
        for (const auto& [id, r] : m_receivers)
            if (!r.removed) targets.emplace_back(id, r.peer);
        std::sort(targets.begin(), targets.end());
        const uint32_t epoch = m_epoch;
        for (const auto& [id, peer] : targets) {
            if (epoch != m_epoch || !m_send) return;
            if (!find(id)) continue; // removed meanwhile
            m_send(peer, packet);
        }
    }

    void VoipHandler::servicePlayback() {
        std::vector<int> ids;
        ids.reserve(m_receivers.size());
        for (const auto& [id, r] : m_receivers) ids.push_back(id);
        std::sort(ids.begin(), ids.end());
        const uint32_t rate = std::clamp<uint32_t>(m_backend ? m_backend->sampleRate() : 16000, 11025, 48000);
        for (int id : ids) {
            Receiver* r = find(id);
            if (!r) continue;
            r->playing = false; // native: reset, then set on a successful write
            if (!m_playback || !m_playbackOpen) { r->frames.clear(); continue; }
            while (!r->frames.empty()) {
                std::vector<int16_t> frame = std::move(r->frames.front());
                r->frames.pop_front();
                if (r->muted) continue;
                if (m_playback->enqueue(keyOf(id), frame, rate, gain(*r), kMaxDeviceSamples))
                    r->playing = true;
            }
        }
    }

    void VoipHandler::drainRemoved() {
        for (auto it = m_receivers.begin(); it != m_receivers.end();) {
            if (it->second.removed) {
                auto cur = it++;
                eraseReceiver(cur);
            } else {
                ++it;
            }
        }
    }

    void VoipHandler::update() {
        if (!m_open || m_updating) return;
        m_updating = true;
        captureAndSend();
        if (m_open) servicePlayback();
        m_updating = false;
        if (m_open) drainRemoved();
    }

    static VoipHandler s_instance;
    VoipHandler& voipHandler() { return s_instance; }
}
