#include "test_main.hpp"
#include "source/VoipHandler.hpp"
#include <deque>
#include <limits>

// Fake backends only: no microphone, no audio device, no Steam.
using namespace network::steam;

namespace {
    struct Capture final : IVoiceBackend {
        bool recording = false;
        int starts = 0, stops = 0, captureCalls = 0;
        size_t lastMaxBytes = 0;
        uint32_t rate = 16000;
        std::deque<std::vector<uint8_t>> frames;
        bool invalidDecode = false;
        bool startRecording() override { recording = true; ++starts; return true; }
        void stopRecording() override { recording = false; ++stops; }
        VoiceCaptureResult capture(std::vector<uint8_t>& out, size_t maxBytes) override {
            ++captureCalls; lastMaxBytes = maxBytes;
            if (frames.empty()) return recording ? VoiceCaptureResult::NoData : VoiceCaptureResult::NotRecording;
            out = std::move(frames.front()); frames.pop_front(); return VoiceCaptureResult::Data;
        }
        uint32_t sampleRate() const override { return rate; }
        bool decompress(std::span<const uint8_t> bytes, std::vector<int16_t>& out,
                        uint32_t, size_t) override {
            if (bytes[0] == 0xFF) return false;
            out = invalidDecode ? std::vector<int16_t>(50001, 1) :
                                  std::vector<int16_t>{1000, -1000, static_cast<int16_t>(bytes[0])};
            return true;
        }
    };
    struct Playback final : IVoicePlayback {
        bool available = true, opened = false;
        int closes = 0;
        std::map<uint64_t, std::vector<int16_t>> played; // all samples ever enqueued, in order
        std::map<uint64_t, float> gains;
        std::map<uint64_t, int> flushes;
        bool open() override { opened = available; return opened; }
        void close() override { opened = false; played.clear(); gains.clear(); ++closes; }
        bool enqueue(uint64_t k, std::span<const int16_t> pcm, uint32_t, float gain, size_t) override {
            if (!opened) return false;
            played[k].insert(played[k].end(), pcm.begin(), pcm.end()); gains[k] = gain; return true;
        }
        void flush(uint64_t k) override { played.erase(k); ++flushes[k]; }
        void remove(uint64_t k) override { played.erase(k); gains.erase(k); }
        void setGain(uint64_t k, float v) override { gains[k] = v; }
    };
    struct Fixture {
        std::shared_ptr<Capture> capture = std::make_shared<Capture>();
        std::shared_ptr<Playback> playback = std::make_shared<Playback>();
        VoipHandler voice{capture, playback};
        std::vector<std::pair<uint64_t, std::vector<uint8_t>>> sent;
        Fixture() {
            voice.setSendFunction([this](uint64_t peer, std::span<const uint8_t> bytes) {
                sent.push_back({peer, {bytes.begin(), bytes.end()}}); return true;
            });
        }
        // Wire payload after the type byte.
        static std::vector<uint8_t> payload(std::vector<uint8_t> bytes) {
            std::vector<uint8_t> p{static_cast<uint8_t>(bytes.size() & 0xFF), static_cast<uint8_t>(bytes.size() >> 8)};
            p.insert(p.end(), bytes.begin(), bytes.end());
            return p;
        }
    };
}

TEST_CASE(voice_open_close_guard_recording_and_update) {
    Fixture f;
    f.voice.startRecording(); CHECK(!f.capture->recording); CHECK_EQ(f.capture->starts, 0);
    f.voice.stopRecording(); CHECK_EQ(f.capture->stops, 0);
    f.voice.update(); CHECK_EQ(f.capture->captureCalls, 0);
    CHECK(!f.voice.addReceiver(1, 100)); // requires open
    f.voice.open(); CHECK(f.voice.isOpen()); CHECK(f.playback->opened);
    f.voice.startRecording(); CHECK(f.voice.isRecording()); CHECK(f.capture->recording);
    f.voice.stopRecording(); CHECK(!f.voice.isRecording()); CHECK_EQ(f.capture->stops, 1);
    f.voice.close(); CHECK(!f.voice.isOpen());
}

TEST_CASE(voice_update_sends_one_0x19_per_receiver_with_exact_bytes) {
    Fixture f; f.voice.open();
    CHECK(f.voice.addReceiver(2, 76561198000000001ULL));
    CHECK(f.voice.addReceiver(4, 76561198000000002ULL));
    f.voice.startRecording();
    f.capture->frames.push_back({0x12, 0x34});
    f.voice.update();
    CHECK_EQ(f.capture->lastMaxBytes, 1024u);
    CHECK_EQ(f.sent.size(), 2u);
    const std::vector<uint8_t> expect{0x19, 0x02, 0x00, 0x12, 0x34};
    if (f.sent.size() == 2) {
        CHECK_EQ(f.sent[0].first, 76561198000000001ULL);
        CHECK_EQ(f.sent[1].first, 76561198000000002ULL);
        CHECK(f.sent[0].second == expect);
        CHECK(f.sent[1].second == expect);
    }
    f.voice.update(); // NoData: nothing sent
    CHECK_EQ(f.sent.size(), 2u);
}

TEST_CASE(voice_zero_or_oversized_capture_is_not_sent) {
    Fixture f; f.voice.open(); f.voice.addReceiver(1, 10); f.voice.startRecording();
    f.capture->frames.push_back({});
    f.capture->frames.push_back(std::vector<uint8_t>(1025, 1)); // more than the 1024 buffer
    f.voice.update(); f.voice.update();
    CHECK(f.sent.empty());
}

TEST_CASE(voice_keeps_draining_after_stop_until_not_recording) {
    Fixture f; f.voice.open(); f.voice.addReceiver(1, 10); f.voice.startRecording();
    f.voice.stopRecording();
    f.capture->frames.push_back({0x56}); // Steam's documented tail after Stop.
    f.voice.update(); CHECK_EQ(f.sent.size(), 1u);
    f.voice.update(); // NotRecording ends the drain
    const int calls = f.capture->captureCalls;
    f.capture->frames.push_back({0x57});
    f.voice.update(); CHECK_EQ(f.capture->captureCalls, calls); CHECK_EQ(f.sent.size(), 1u);
}

TEST_CASE(voice_receive_decodes_queues_and_sets_playing_flag) {
    Fixture f; f.voice.open(); f.voice.addReceiver(3, 12); f.voice.addReceiver(8, 13);
    CHECK(!f.voice.receiveVoice(99, Fixture::payload({7}))); // unknown peer
    CHECK(f.voice.receiveVoice(12, Fixture::payload({7})));
    CHECK(f.playback->played.empty()); // queued until update
    f.voice.setOutVolume(.5f); f.voice.setVoiceReceiverVolume(3, .25f);
    f.voice.update();
    CHECK(f.playback->played[3] == std::vector<int16_t>({1000, -1000, 7}));
    CHECK_EQ(f.playback->gains[3], .125f);
    auto playing = f.voice.voiceReceiversPlaying();
    CHECK_EQ(playing.size(), 2u); CHECK(playing[3]); CHECK(!playing[8]);
    f.voice.update(); // flag is reset when nothing new was written
    CHECK(!f.voice.voiceReceiversPlaying()[3]);
}

TEST_CASE(voice_rejects_malformed_packets_and_bad_decode) {
    Fixture f; f.voice.open(); f.voice.addReceiver(1, 1);
    CHECK(!f.voice.receiveVoice(1, {}));
    CHECK(!f.voice.receiveVoice(1, Fixture::payload({})));              // zero length
    CHECK(!f.voice.receiveVoice(1, std::vector<uint8_t>{5, 0, 1}));     // length mismatch
    CHECK(!f.voice.receiveVoice(1, Fixture::payload({0xFF})));          // decoder error
    f.capture->invalidDecode = true;
    CHECK(!f.voice.receiveVoice(1, Fixture::payload({1})));             // too many samples
    f.voice.update(); CHECK(f.playback->played.empty());
}

TEST_CASE(voice_mute_and_volume_are_per_receiver) {
    Fixture f; f.voice.open(); f.voice.addReceiver(1, 11); f.voice.addReceiver(2, 22, true);
    CHECK(!f.voice.isVoiceReceiverMuted(1)); CHECK(f.voice.isVoiceReceiverMuted(2)); // add mute flag
    CHECK(!f.voice.receiveVoice(22, Fixture::payload({1})));
    CHECK(f.voice.receiveVoice(11, Fixture::payload({2})));
    f.voice.muteVoiceReceiver(1, true);
    CHECK(f.voice.isVoiceReceiverMuted(1));
    CHECK_EQ(f.playback->flushes[1], 1);
    f.voice.update(); CHECK(f.playback->played.empty()); // queued frame was discarded
    CHECK(!f.voice.receiveVoice(11, Fixture::payload({2})));
    f.voice.muteVoiceReceiver(1, false);
    CHECK(f.voice.receiveVoice(11, Fixture::payload({3})));
    f.voice.setVoiceReceiverVolume(2, -1); CHECK_EQ(f.voice.voiceReceiverVolume(2), 0.f);
    f.voice.setVoiceReceiverVolume(2, std::numeric_limits<float>::quiet_NaN()); CHECK_EQ(f.voice.voiceReceiverVolume(2), 0.f);
    f.voice.setVoiceReceiverVolume(2, 7); CHECK_EQ(f.voice.voiceReceiverVolume(2), 1.f);
    f.voice.setOutVolume(9); CHECK_EQ(f.voice.outVolume(), 1.f);
    f.voice.setOutVolume(std::numeric_limits<float>::quiet_NaN()); CHECK_EQ(f.voice.outVolume(), 0.f);
}

TEST_CASE(voice_playing_table_keyed_by_receiver_id_includes_false) {
    Fixture f; f.voice.open();
    CHECK(f.voice.addReceiver(5, 700)); CHECK(f.voice.addReceiver(6, 800));
    CHECK(!f.voice.addReceiver(5, 900));  // duplicate receiver id
    CHECK(!f.voice.addReceiver(7, 700));  // duplicate peer
    CHECK(!f.voice.addReceiver(7, 0));    // invalid peer
    f.voice.receiveVoice(700, Fixture::payload({1})); f.voice.update();
    const auto playing = f.voice.voiceReceiversPlaying();
    CHECK_EQ(playing.size(), 2u);
    CHECK(playing.at(5)); CHECK(!playing.at(6)); CHECK(!playing.contains(700));
}

TEST_CASE(voice_queue_is_bounded_and_drops_oldest) {
    Fixture f; f.voice.open(); f.voice.addReceiver(1, 1);
    for (uint8_t i = 1; i <= 20; ++i) f.voice.receiveVoice(1, Fixture::payload({i}));
    f.voice.update();
    const auto& pcm = f.playback->played[1];
    CHECK_EQ(pcm.size(), VoipHandler::kMaxQueuedFrames * 3);
    CHECK_EQ(pcm[2], 5);   // frames 1..4 dropped
    CHECK_EQ(pcm.back(), 20);
}

TEST_CASE(voice_remove_receiver_during_update_is_deferred) {
    Fixture f; f.voice.open(); f.voice.addReceiver(1, 1); f.voice.addReceiver(2, 2);
    f.voice.startRecording(); f.capture->frames.push_back({9});
    f.voice.receiveVoice(2, Fixture::payload({4}));
    f.voice.setSendFunction([&](uint64_t peer, std::span<const uint8_t> b) {
        f.sent.push_back({peer, {b.begin(), b.end()}});
        f.voice.removeReceiver(2); // while update() is in the send loop
        CHECK(!f.voice.voiceReceiversPlaying().contains(2));
        return true;
    });
    f.voice.update();
    CHECK_EQ(f.sent.size(), 1u);  // receiver 2 was never sent to
    CHECK(!f.playback->played.contains(2)); // nor played
    CHECK(f.voice.addReceiver(2, 2)); // fully gone afterwards
    CHECK_EQ(f.voice.voiceReceiversPlaying().size(), 2u);
}

TEST_CASE(voice_close_tears_everything_down_even_from_send_callback) {
    Fixture f; f.voice.open(); f.voice.addReceiver(1, 1); f.voice.addReceiver(2, 2);
    f.voice.startRecording(); f.capture->frames.push_back({9});
    f.voice.receiveVoice(1, Fixture::payload({3}));
    f.voice.setSendFunction([&](uint64_t, std::span<const uint8_t>) { f.voice.close(); return true; });
    f.voice.update();
    CHECK(!f.voice.isOpen()); CHECK(!f.voice.isRecording());
    CHECK_EQ(f.capture->stops, 1); CHECK_EQ(f.playback->closes, 1); CHECK(!f.playback->opened);
    CHECK(f.voice.voiceReceiversPlaying().empty());
    CHECK(!f.voice.receiveVoice(1, Fixture::payload({3})));
    f.voice.open(); CHECK(f.voice.voiceReceiversPlaying().empty()); // receivers do not survive close
}

TEST_CASE(voice_no_device_still_captures_and_drops_receive) {
    Fixture f; f.playback->available = false; f.voice.open(); CHECK(f.voice.isOpen());
    CHECK(f.voice.addReceiver(1, 2));
    f.voice.startRecording(); f.capture->frames.push_back({1}); f.voice.update();
    CHECK_EQ(f.sent.size(), 1u);
    CHECK(!f.voice.receiveVoice(2, Fixture::payload({1})));
    CHECK(!f.voice.voiceReceiversPlaying()[1]);
}
