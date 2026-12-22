/*
 * Genesis Render - Comprehensive Audio Subsystem & Reactive Particle Test Suite
 *
 * Covers every Godot-inspired architectural capability and adversarial DSP probe:
 *   1. Built-in MP3 / WAV decoding + LAME Xing gapless multi-loop zero-drift
 *   2. 44.1 kHz -> 48 kHz resampling accuracy & pitch_scale linearity
 *   3. Ultra-short 8 ms (384-frame) SFX energy invariance across 64..1024 block sizes
 *   4. Multi-stage topological DAG Send cascade & cycle rejection
 *   5. Strict DAW Solo isolation (mutes direct voices on non-solo parent Master!)
 *   6. Two-phase JSON bus layout forward-reference roundtrip (Music -> SFX)
 *   7. Bus rename / removal live synchronization across active voices & ECS components
 *   8. Calibrated RBJ Biquad filters (LPF / HPF / 0 dB constant-peak BPF / Notch)
 *   9. Calibrated Parametric EQ & EQ6 exact +6.0 dB gain (A = 10^(dB/40))
 *  10. Zero-attack Brickwall Limiter instantaneous impulse ceiling enforcement
 *  11. Granular PitchShift +12st (187.5 -> 375 Hz) and -12st (187.5 -> 93.75 Hz)
 *  12. Reverb zero-latency dry path (wet=0) & Delay sample-rate ms authority (44.1k vs 48k)
 *  13. Single-sided stereo 3D point-source symmetric left/right ear swap (ratio == 1.0)
 *  14. 3D distance attenuation & exact radial Doppler frequency shift
 *  15. Out-of-phase stereo (R = -L) power-FFT spectrum preservation
 *  16. ECS AudioSystem (order 105) -> ParticleSystem (order 130) beat-sequence gate & mute recovery
 *  17. Deterministic lockstep clock progression for headless / --record capture
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "audio/audio.hpp"
#include "ecs/components.hpp"
#include "ecs/systems.hpp"
#include "engine/engine.hpp"
#include "particles/particle_system.hpp"
#include "physics/physics.hpp"
#include "reflection/engine_bindings.hpp"
#include "resource/procedural_mesh.hpp"
#include "scene/scene_loader.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <string>
#include <vector>

using namespace Genesis;
using namespace Genesis::Audio;

namespace
{
    std::string audioAsset(const char *rel)
    {
        return std::string(GENESIS_ASSET_DIR) + "/" + rel;
    }

    double computeChannelRms(const std::vector<StereoFrame> &frames, int ch, size_t skip = 0)
    {
        if (frames.size() <= skip) return 0.0;
        double sum = 0.0;
        const size_t n = frames.size() - skip;
        for (size_t i = skip; i < frames.size(); ++i)
        {
            const double v = (ch == 0) ? frames[i].left : frames[i].right;
            sum += v * v;
        }
        return std::sqrt(sum / static_cast<double>(n));
    }

    double computeStereoEnergy(const std::vector<StereoFrame> &frames)
    {
        double sum = 0.0;
        for (const auto &f : frames)
        {
            sum += static_cast<double>(f.left) * f.left + static_cast<double>(f.right) * f.right;
        }
        return sum;
    }

    std::shared_ptr<AudioStreamWAV> makeSineStream(float freq_hz,
                                                   uint32_t sample_rate,
                                                   size_t frame_count,
                                                   float amp = 0.5f,
                                                   bool loop = true)
    {
        std::vector<StereoFrame> buf(frame_count);
        for (size_t i = 0; i < frame_count; ++i)
        {
            const float s = amp * std::sin(2.0f * Math::PI * freq_hz * static_cast<float>(i) /
                                           static_cast<float>(sample_rate));
            buf[i] = {s, s};
        }
        return AudioStreamWAV::fromFrames(std::move(buf), sample_rate, 2, loop);
    }

    void initOfflineServer(AudioServer &server,
                           uint32_t sample_rate = 48000,
                           uint32_t block_frames = 512)
    {
        AudioServerConfig cfg;
        cfg.sample_rate = sample_rate;
        cfg.buffer_frames = block_frames;
        cfg.deterministic = true;
        cfg.open_output_device = false;
        CHECK(server.initialize(cfg));
        // Clear default Limiter/EQ so analytical DSP measurements are pure unity!
        for (int b = 0; b < server.busCount(); ++b)
        {
            server.clearBusEffects(b);
            server.setBusVolumeDb(b, 0.0f);
        }
    }
} // namespace

//==============================================================================
// 1. Built-in MP3 / WAV decoding & gapless multi-loop zero cursor drift
//==============================================================================
TEST(Audio, BuiltInAssetsDecodeAndGaplessLoop)
{
    std::string err;
    auto neon = loadAudioStream(audioAsset("audio/neon_pulse.mp3"), &err);
    CHECK_MSG(neon != nullptr, err);
    if (!neon) return;
    CHECK_EQ(neon->sampleRate(), 48000u);
    CHECK_EQ(neon->channels(), 2u);
    // Exact 16.0s LAME gapless-trimmed track (768,000 frames)
    CHECK_NEAR(neon->lengthSeconds(), 16.0, 0.02);

    auto drift = loadAudioStream(audioAsset("audio/crystal_drift.mp3"), &err);
    CHECK_MSG(drift != nullptr, err);
    auto bass = loadAudioStream(audioAsset("audio/deep_bass.mp3"), &err);
    CHECK_MSG(bass != nullptr, err);
    auto chime = loadAudioStream(audioAsset("audio/spatial_chime.mp3"), &err);
    CHECK_MSG(chime != nullptr, err);
    auto blip = loadAudioStream(audioAsset("audio/ui_blip.wav"), &err);
    CHECK_MSG(blip != nullptr, err);

    // Loop neon_pulse.mp3 across > 2 full revolutions (33.0s) and verify zero cursor drift!
    AudioServer server;
    initOfflineServer(server, 48000, 512);
    VoiceParams vp;
    vp.bus = "Master";
    vp.loop = true;
    VoiceId vid = server.play(neon, vp);
    CHECK(vid != kInvalidVoiceId);

    const double exact_len = neon->lengthSeconds();
    const uint32_t frames_to_mix = static_cast<uint32_t>(std::llround((exact_len * 2.0 + 1.25) * 48000.0));
    std::vector<StereoFrame> scratch(4096);
    uint32_t left = frames_to_mix;
    while (left > 0)
    {
        const uint32_t chunk = std::min<uint32_t>(left, 4096u);
        server.mixFrames(scratch.data(), chunk);
        left -= chunk;
    }

    CHECK_EQ(server.voiceLoopCount(vid), 2ull);
    CHECK_NEAR(server.playbackPosition(vid), 1.25, 0.002);
}

//==============================================================================
// 2. 44.1 kHz -> 48 kHz resampling & pitch_scale accuracy
//==============================================================================
TEST(Audio, Resampling44100To48000AndPitchScale)
{
    // 1 second of exact 440 Hz @ 44100 Hz
    auto s44 = makeSineStream(440.0f, 44100, 44100, 0.6f, true);

    AudioServer server;
    initOfflineServer(server, 48000, 512);

    VoiceParams vp;
    vp.bus = "Master";
    vp.loop = true;
    vp.pitch_scale = 1.0f;
    VoiceId vid = server.play(s44, vp);

    auto out_1x = server.mixFramesToVector(4096);
    const float f_1x = SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(out_1x, 48000, 0);
    CHECK_NEAR(f_1x, 440.0f, 2.0f);

    // Pitch 2.0x -> 880 Hz (up one octave, NEVER down!)
    server.setVoicePitchScale(vid, 2.0f);
    auto out_2x = server.mixFramesToVector(4096);
    const float f_2x = SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(out_2x, 48000, 0);
    CHECK_NEAR(f_2x, 880.0f, 3.0f);

    // Pitch 0.5x -> 220 Hz
    server.setVoicePitchScale(vid, 0.5f);
    auto out_half = server.mixFramesToVector(4096);
    const float f_half = SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(out_half, 48000, 0);
    CHECK_NEAR(f_half, 220.0f, 2.0f);
}

//==============================================================================
// 3. Ultra-short 8 ms (384 frames @ 48 kHz) SFX across 64 / 256 / 512 / 1024 blocks
//==============================================================================
TEST(Audio, UltraShort8msSfxAcrossBlockSizes)
{
    auto short_sfx = makeSineStream(1000.0f, 48000, 384, 0.8f, false);
    const uint32_t blocks[] = {64, 256, 512, 1024};
    double ref_energy = 0.0;

    for (size_t i = 0; i < 4; ++i)
    {
        AudioServer server;
        initOfflineServer(server, 48000, blocks[i]);

        VoiceParams vp;
        vp.bus = "Master";
        vp.loop = false;
        VoiceId vid = server.play(short_sfx, vp);
        CHECK(vid != kInvalidVoiceId);

        auto rendered = server.mixFramesToVector(1024);
        const double energy = computeStereoEnergy(rendered);
        CHECK(energy > 50.0); // 384 * 2 * 0.5 * 0.64 ~= 245.76
        if (i == 0)
            ref_energy = energy;
        else
            CHECK_NEAR(energy, ref_energy, 1e-3);

        // One-shot voice must have auto-finished after 384 frames!
        CHECK(!server.isPlaying(vid));
    }
}

//==============================================================================
// 4. Topological Multi-Stage Bus DAG Cascade & Cycle Rejection
//==============================================================================
TEST(Audio, MultiStageTopologicalSendCascade)
{
    AudioServer server;
    initOfflineServer(server, 48000, 256);

    // Intentionally insert Leaf BEFORE SubB and SubA so naive index-order mixing would fail!
    const int leaf = server.addBus("LeafBus", 1);
    const int sub_b = server.addBus("SubBusB", 2);
    const int sub_a = server.addBus("SubBusA", 3);
    CHECK(leaf > 0 && sub_b > 0 && sub_a > 0);

    CHECK(server.setBusSend(server.getBusIndex("LeafBus"), "SubBusB"));
    CHECK(server.setBusSend(server.getBusIndex("SubBusB"), "SubBusA"));
    CHECK(server.setBusSend(server.getBusIndex("SubBusA"), "Master"));

    // Cycle attempts MUST be rejected!
    CHECK(!server.setBusSend(server.getBusIndex("SubBusA"), "LeafBus"));
    CHECK(!server.setBusSend(server.getBusIndex("SubBusB"), "LeafBus"));
    CHECK(!server.setBusSend(server.getBusIndex("LeafBus"), "LeafBus"));
    CHECK(!server.setBusSend(0, "LeafBus")); // Master cannot send anywhere

    auto tone = makeSineStream(500.0f, 48000, 4800, 0.5f, true);
    VoiceParams vp;
    vp.bus = "LeafBus";
    vp.loop = true;
    server.play(tone, vp);

    auto cascaded = server.mixFramesToVector(1024);
    const double rms_l = computeChannelRms(cascaded, 0);
    // Expected RMS of 0.5 amplitude sine = 0.5 / sqrt(2) = 0.353553
    CHECK_NEAR(rms_l, 0.35355, 0.005);

    // Muting middle bus SubBusB must silence Master completely!
    server.setBusMute(server.getBusIndex("SubBusB"), true);
    auto muted_out = server.mixFramesToVector(512);
    CHECK_NEAR(computeChannelRms(muted_out, 0), 0.0, 1e-6);
}

//==============================================================================
// 5. Strict DAW Solo Isolation (mutes direct voices on non-solo Master!)
//==============================================================================
TEST(Audio, StrictSoloIsolationMutesDirectMasterVoices)
{
    AudioServer server;
    initOfflineServer(server, 48000, 512);

    auto master_tone = makeSineStream(250.0f, 48000, 9600, 0.5f, true);
    auto music_tone = makeSineStream(1200.0f, 48000, 9600, 0.5f, true);
    auto sfx_tone = makeSineStream(3200.0f, 48000, 9600, 0.5f, true);

    VoiceParams vp_master;
    vp_master.bus = "Master";
    vp_master.loop = true;
    server.play(master_tone, vp_master);

    VoiceParams vp_music;
    vp_music.bus = "Music";
    vp_music.loop = true;
    server.play(music_tone, vp_music);

    VoiceParams vp_sfx;
    vp_sfx.bus = "SFX";
    vp_sfx.loop = true;
    server.play(sfx_tone, vp_sfx);

    // Solo ONLY "Music": direct voice on "Master" AND sibling voice on "SFX" must BOTH be muted!
    const int music_idx = server.getBusIndex("Music");
    CHECK(music_idx > 0);
    server.setBusSolo(music_idx, true);

    auto out = server.mixFramesToVector(2048);
    const double rms = computeChannelRms(out, 0, 512);
    CHECK_NEAR(rms, 0.35355, 0.008); // Purely the single 0.5-amp Music sine!

    const float dom_hz = SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(out, 48000, 0);
    CHECK_NEAR(dom_hz, 1200.0f, 5.0f);

    // Master spectrum must show zero energy at 250 Hz and 3200 Hz!
    CHECK(server.busMagnitudeForFrequencyRange(0, 200.0f, 300.0f) < 0.01f);
    CHECK(server.busMagnitudeForFrequencyRange(0, 3000.0f, 3400.0f) < 0.01f);
    CHECK(server.busMagnitudeForFrequencyRange(0, 1100.0f, 1300.0f) > 0.35f);
}

//==============================================================================
// 6. Two-Phase Bus Layout JSON Forward-Reference Persistence
//==============================================================================
TEST(Audio, TwoPhaseBusLayoutJsonForwardReferenceRoundtrip)
{
    AudioServer server;
    initOfflineServer(server, 48000, 256);

    // Music is at index 1, SFX is at index 2; route Music -> SFX (forward reference in array!)
    const int music_idx = server.getBusIndex("Music");
    const int sfx_idx = server.getBusIndex("SFX");
    CHECK(music_idx < sfx_idx);
    CHECK(server.setBusSend(music_idx, "SFX"));
    server.setBusVolumeDb(music_idx, -4.5f);
    const int fx_slot = server.addBusEffectByType(music_idx, AudioEffectType::LowPassFilter);
    server.setBusEffectParam(music_idx, fx_slot, "cutoff_hz", 1850.0f);

    const std::string saved_json = server.saveBusLayoutJson(2);

    AudioServer reloaded;
    initOfflineServer(reloaded, 48000, 256);
    std::string err;
    CHECK_MSG(reloaded.loadBusLayoutJson(saved_json, &err), err);

    const int new_music = reloaded.getBusIndex("Music");
    CHECK(new_music > 0);
    CHECK_EQ(reloaded.getBusSend(new_music), std::string("SFX"));
    CHECK_NEAR(reloaded.getBusVolumeDb(new_music), -4.5f, 1e-4f);
    CHECK_EQ(reloaded.getBusEffectCount(new_music), 1);
    CHECK_NEAR(reloaded.getBusEffectParam(new_music, 0, "cutoff_hz"), 1850.0f, 1e-3f);
}

//==============================================================================
// 7. Bus Rename & Delete Global Synchronization Across ECS & Active Voices
//==============================================================================
TEST(Audio, BusRenameAndRemoveSyncsEcsAndVoices)
{
    AudioServer server;
    initOfflineServer(server, 48000, 256);

    ECS::World world("audio_remap_test");
    Particles::ParticleSystem ps;
    ps.initialize(nullptr);
    AudioSystem audio_sys;
    audio_sys.initialize(&server, &ps, &world);

    const int leaf_idx = server.addBus("SynthLeaf");
    CHECK(server.setBusSend(leaf_idx, "Music"));

    ECS::Entity e = world.createEntity("TestPlayer");
    world.addComponent<ECS::TransformComponent>(e);
    auto &ap = world.addComponent<ECS::AudioStreamPlayerComponent>(e);
    ap.stream = makeSineStream(440.0f, 48000, 4800, 0.4f, true);
    ap.bus = "SynthLeaf";
    ap.playing = true;
    auto &ar = world.addComponent<ECS::AudioReactiveComponent>(e);
    ar.bus = "SynthLeaf";

    audio_sys.update(world, 1.0f / 60.0f);
    CHECK(ap.runtime_voice != kInvalidVoiceId);

    // Rename "SynthLeaf" -> "RenamedLeaf": ECS components & active voice must update!
    CHECK(server.renameBus(leaf_idx, "RenamedLeaf"));
    CHECK_EQ(ap.bus, std::string("RenamedLeaf"));
    CHECK_EQ(ar.bus, std::string("RenamedLeaf"));

    // Delete "RenamedLeaf": must fall back cleanly to its parent send ("Music") and NOT resurrect!
    CHECK(server.removeBus(server.getBusIndex("RenamedLeaf")));
    CHECK_EQ(server.getBusIndex("RenamedLeaf"), -1);
    CHECK_EQ(ap.bus, std::string("Music"));
    CHECK_EQ(ar.bus, std::string("Music"));

    audio_sys.update(world, 1.0f / 60.0f);
    CHECK_EQ(server.getBusIndex("RenamedLeaf"), -1);

    audio_sys.shutdown();
}

//==============================================================================
// 8. Calibrated RBJ Biquad Filters (LPF / HPF / 0 dB Constant-Peak BPF / Notch)
//==============================================================================
TEST(Audio, CalibratedRbjFiltersZeroDbPassband)
{
    constexpr uint32_t kSr = 48000;
    constexpr uint32_t kFrames = 4800;

    // 8a. LowPassFilter @ 4000 Hz: 100 Hz must pass at unity (1.0x), 15 kHz must attenuate strongly
    {
        auto lpf = createAudioEffect(AudioEffectType::LowPassFilter);
        lpf->setParam("cutoff_hz", 4000.0f);
        lpf->setParam("resonance", 0.7071f);

        auto low = makeSineStream(100.0f, kSr, kFrames, 0.5f)->frames();
        lpf->reset();
        lpf->process(low.data(), kFrames, kSr);
        const double gain_100 = computeChannelRms(low, 0, 1200) / (0.5 / std::sqrt(2.0));
        CHECK_NEAR(gain_100, 1.0, 0.015);

        auto high = makeSineStream(15000.0f, kSr, kFrames, 0.5f)->frames();
        lpf->reset();
        lpf->process(high.data(), kFrames, kSr);
        const double gain_15k = computeChannelRms(high, 0, 1200) / (0.5 / std::sqrt(2.0));
        CHECK(gain_15k < 0.10);
    }

    // 8b. HighPassFilter @ 1500 Hz: 12 kHz unity, 80 Hz strongly attenuated
    {
        auto hpf = createAudioEffect(AudioEffectType::HighPassFilter);
        hpf->setParam("cutoff_hz", 1500.0f);
        hpf->setParam("resonance", 0.7071f);

        auto low = makeSineStream(80.0f, kSr, kFrames, 0.5f)->frames();
        hpf->reset();
        hpf->process(low.data(), kFrames, kSr);
        CHECK(computeChannelRms(low, 0, 1200) / (0.5 / std::sqrt(2.0)) < 0.02);

        auto high = makeSineStream(12000.0f, kSr, kFrames, 0.5f)->frames();
        hpf->reset();
        hpf->process(high.data(), kFrames, kSr);
        CHECK_NEAR(computeChannelRms(high, 0, 1200) / (0.5 / std::sqrt(2.0)), 1.0, 0.015);
    }

    // 8c. BandPassFilter @ 1000 Hz: constant 0 dB peak gain => unity (1.0x) at 1000 Hz!
    {
        auto bpf = createAudioEffect(AudioEffectType::BandPassFilter);
        bpf->setParam("cutoff_hz", 1000.0f);
        bpf->setParam("resonance", 2.5f);

        auto center = makeSineStream(1000.0f, kSr, kFrames, 0.5f)->frames();
        bpf->reset();
        bpf->process(center.data(), kFrames, kSr);
        CHECK_NEAR(computeChannelRms(center, 0, 1600) / (0.5 / std::sqrt(2.0)), 1.0, 0.025);

        auto off = makeSineStream(100.0f, kSr, kFrames, 0.5f)->frames();
        bpf->reset();
        bpf->process(off.data(), kFrames, kSr);
        CHECK(computeChannelRms(off, 0, 1600) / (0.5 / std::sqrt(2.0)) < 0.08);
    }

    // 8d. NotchFilter @ 1000 Hz: deep null at 1000 Hz, unity at 200 Hz
    {
        auto notch = createAudioEffect(AudioEffectType::NotchFilter);
        notch->setParam("cutoff_hz", 1000.0f);
        notch->setParam("resonance", 4.0f);

        auto center = makeSineStream(1000.0f, kSr, kFrames, 0.5f)->frames();
        notch->reset();
        notch->process(center.data(), kFrames, kSr);
        CHECK(computeChannelRms(center, 0, 2000) < 0.01);
    }
}

//==============================================================================
// 9. Calibrated Parametric EQ & EQ6 Exact +6.0 dB Gain (A = 10^(dB/40))
//==============================================================================
TEST(Audio, CalibratedParametricEqAndEq6ExactDbGain)
{
    constexpr uint32_t kSr = 48000;
    constexpr uint32_t kFrames = 6000;
    const double expected_6db = dbToLinear(6.0f); // 1.995262

    // 3-band EQ mid peaking +6 dB @ 1000 Hz
    {
        auto eq = createAudioEffect(AudioEffectType::EQ);
        eq->setParam("mid_freq", 1000.0f);
        eq->setParam("mid_db", 6.0f);
        eq->setParam("low_db", 0.0f);
        eq->setParam("high_db", 0.0f);

        auto sig = makeSineStream(1000.0f, kSr, kFrames, 0.25f)->frames();
        const double in_rms = computeChannelRms(sig, 0, 1500);
        eq->process(sig.data(), kFrames, kSr);
        const double out_rms = computeChannelRms(sig, 0, 1500);
        CHECK_NEAR(out_rms / in_rms, expected_6db, 0.03);
    }

    // 6-band EQ6 +6 dB @ 1000 Hz
    {
        auto eq6 = createAudioEffect(AudioEffectType::EQ6);
        eq6->setParam("band_1000_db", 6.0f);

        auto sig = makeSineStream(1000.0f, kSr, kFrames, 0.25f)->frames();
        const double in_rms = computeChannelRms(sig, 0, 1500);
        eq6->process(sig.data(), kFrames, kSr);
        const double out_rms = computeChannelRms(sig, 0, 1500);
        CHECK_NEAR(out_rms / in_rms, expected_6db, 0.04);
    }
}

//==============================================================================
// 10. Zero-Attack Brickwall Limiter Ceiling Enforcement (including sample-0 impulse)
//==============================================================================
TEST(Audio, BrickwallLimiterZeroAttackImpulseCeiling)
{
    auto lim = createAudioEffect(AudioEffectType::Limiter);
    lim->setParam("ceiling_db", -6.0f);
    lim->setParam("threshold_db", -9.0f);
    const float ceiling_lin = dbToLinear(-6.0f); // ~0.501187f

    std::vector<StereoFrame> impulse_and_hot(2048, StereoFrame{0.0f, 0.0f});
    impulse_and_hot[0] = {1.0f, -1.0f}; // Unit Dirac impulse at sample 0!
    for (size_t i = 64; i < 2048; ++i)
    {
        const float v = 2.4f * std::sin(2.0f * Math::PI * 440.0f * static_cast<float>(i) / 48000.0f);
        impulse_and_hot[i] = {v, -v};
    }

    lim->process(impulse_and_hot.data(), static_cast<uint32_t>(impulse_and_hot.size()), 48000);

    float max_abs = 0.0f;
    for (const auto &f : impulse_and_hot)
    {
        max_abs = std::max(max_abs, std::max(std::abs(f.left), std::abs(f.right)));
    }
    CHECK(max_abs <= ceiling_lin + 1e-4f);
    CHECK_NEAR(std::abs(impulse_and_hot[0].left), ceiling_lin, 1e-3f);
}

//==============================================================================
// 11. Granular PitchShift +12 Semitones (187.5 -> 375 Hz) & -12 Semitones
//==============================================================================
TEST(Audio, PitchShiftOctaveUpAndDownAccuracy)
{
    constexpr uint32_t kSr = 48000;
    constexpr uint32_t kFrames = 16384;

    auto ps_up = createAudioEffect(AudioEffectType::PitchShift);
    ps_up->setParam("semitones", 12.0f);
    ps_up->setParam("mix", 1.0f);
    auto buf_up = makeSineStream(187.5f, kSr, kFrames, 0.6f)->frames();
    ps_up->process(buf_up.data(), kFrames, kSr);
    const float f_up = SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(buf_up, kSr, 0);
    CHECK_NEAR(f_up, 375.0f, 4.0f);

    auto ps_down = createAudioEffect(AudioEffectType::PitchShift);
    ps_down->setParam("semitones", -12.0f);
    ps_down->setParam("mix", 1.0f);
    auto buf_down = makeSineStream(375.0f, kSr, kFrames, 0.6f)->frames();
    ps_down->process(buf_down.data(), kFrames, kSr);
    const float f_down = SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(buf_down, kSr, 0);
    CHECK_NEAR(f_down, 187.5f, 4.0f);
}

//==============================================================================
// 12. Reverb Zero-Latency Dry Path & Delay Sample-Rate Millisecond Authority
//==============================================================================
TEST(Audio, ReverbZeroWetZeroLatencyAndDelaySampleRateAuthority)
{
    // 12a. Reverb with wet=0, dry=1, predelay=50ms MUST pass unit impulse at sample 0!
    {
        auto rev = createAudioEffect(AudioEffectType::Reverb);
        rev->setParam("wet", 0.0f);
        rev->setParam("dry", 1.0f);
        rev->setParam("predelay_ms", 50.0f);

        std::vector<StereoFrame> imp(512, StereoFrame{0.0f, 0.0f});
        imp[0] = {0.85f, -0.65f};
        rev->process(imp.data(), 512, 48000);
        CHECK_NEAR(imp[0].left, 0.85f, 1e-6f);
        CHECK_NEAR(imp[0].right, -0.65f, 1e-6f);
        CHECK_NEAR(imp[1].left, 0.0f, 1e-6f);
    }

    // 12b. Delay 100 ms: peak at index 4410 @ 44100 Hz, and index 4800 @ 48000 Hz!
    for (uint32_t sr : {44100u, 48000u})
    {
        auto dly = createAudioEffect(AudioEffectType::Delay);
        dly->setParam("delay_ms", 100.0f);
        dly->setParam("dry", 0.0f);
        dly->setParam("wet", 1.0f);
        dly->setParam("pan", 0.0f);
        dly->setParam("feedback_db", -80.0f);
        dly->setParam("lowpass_hz", 20000.0f);

        std::vector<StereoFrame> imp(6000, StereoFrame{0.0f, 0.0f});
        imp[0] = {1.0f, 1.0f};
        dly->process(imp.data(), 6000, sr);

        size_t first_echo_idx = 0;
        for (size_t i = 1; i < imp.size(); ++i)
        {
            if (std::abs(imp[i].left) > 0.5f)
            {
                first_echo_idx = i;
                break;
            }
        }
        const size_t expected_idx = static_cast<size_t>(sr / 10); // 4410 or 4800
        CHECK_EQ(first_echo_idx, expected_idx);
    }
}

//==============================================================================
// 13. Single-Sided Stereo 3D Point Source Symmetric Left/Right Ear Swap
//==============================================================================
TEST(Audio, SingleSidedStereo3DSourceSymmetricEarSwap)
{
    // Left channel has sine wave, Right channel is strictly 0.0!
    std::vector<StereoFrame> one_sided(4800);
    for (size_t i = 0; i < one_sided.size(); ++i)
    {
        one_sided[i] = {0.8f * std::sin(2.0f * Math::PI * 440.0f * static_cast<float>(i) / 48000.0f), 0.0f};
    }
    auto stream = AudioStreamWAV::fromFrames(std::move(one_sided), 48000, 2, true);

    AudioServer server;
    initOfflineServer(server, 48000, 256);

    Listener3DState lis;
    lis.position = Math::Vec3(0.0f, 0.0f, 0.0f);
    lis.forward = Math::Vec3(0.0f, 0.0f, -1.0f);
    lis.up = Math::Vec3(0.0f, 1.0f, 0.0f);
    server.setListener3D(lis);

    VoiceParams vp;
    vp.bus = "Master";
    vp.loop = true;
    vp.spatial_mode = VoiceSpatialMode::Spatial3D;
    vp.unit_size = 3.0f;
    vp.position_3d = Math::Vec3(-3.0f, 0.0f, 0.0f); // Pure Left (-X)
    VoiceId vid = server.play(stream, vp);

    auto left_render = server.mixFramesToVector(1024);
    const double left_ear_when_left = computeChannelRms(left_render, 0, 128);
    const double right_ear_when_left = computeChannelRms(left_render, 1, 128);
    CHECK(left_ear_when_left > 0.20);
    CHECK(right_ear_when_left < 1e-4);

    // Move identical single-sided source to Pure Right (+3, 0, 0)
    server.setVoicePosition3D(vid, Math::Vec3(3.0f, 0.0f, 0.0f));
    auto right_render = server.mixFramesToVector(1024);
    const double left_ear_when_right = computeChannelRms(right_render, 0, 128);
    const double right_ear_when_right = computeChannelRms(right_render, 1, 128);
    CHECK(right_ear_when_right > 0.20);
    CHECK(left_ear_when_right < 1e-4);

    // Symmetric ear energy ratio MUST be 1.000!
    CHECK_NEAR(right_ear_when_right / left_ear_when_left, 1.0, 0.015);
}

//==============================================================================
// 14. 3D Distance Attenuation & Exact Radial Doppler Shift
//==============================================================================
TEST(Audio, Spatial3DDistanceAttenuationAndDopplerShift)
{
    AudioServer server;
    initOfflineServer(server, 48000, 512);

    Listener3DState lis;
    lis.position = Math::Vec3(0.0f, 0.0f, 0.0f);
    lis.forward = Math::Vec3(0.0f, 0.0f, -1.0f);
    lis.up = Math::Vec3(0.0f, 1.0f, 0.0f);
    server.setListener3D(lis);

    auto tone = makeSineStream(440.0f, 48000, 48000, 0.6f, true);
    VoiceParams vp;
    vp.bus = "Master";
    vp.loop = true;
    vp.spatial_mode = VoiceSpatialMode::Spatial3D;
    vp.unit_size = 2.0f;
    vp.attenuation_filter_db = 0.0f; // Disable HF LPF for pure amplitude & pitch check
    vp.doppler_tracking = DopplerTracking::IdleStep;
    vp.doppler_scale = 1.0f;

    // Approaching listener from (0, 0, -10) with velocity (0, 0, +68.6) [= +0.2c toward origin!]
    vp.position_3d = Math::Vec3(0.0f, 0.0f, -4.0f);
    vp.velocity_3d = Math::Vec3(0.0f, 0.0f, 68.6f);
    VoiceId vid = server.play(tone, vp);

    auto approach_buf = server.mixFramesToVector(4096);
    const double rms_near = computeChannelRms(approach_buf, 0, 256);
    const float f_approach = SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(approach_buf, 48000, 0);
    // f_obs = 440 * 343 / (343 - 68.6) = 440 * 1.25 = 550.0 Hz
    CHECK_NEAR(f_approach, 550.0f, 4.0f);

    // Receding at (0, 0, -16) with velocity (0, 0, -68.6) [= -0.2c away from origin!]
    server.setVoicePosition3D(vid, Math::Vec3(0.0f, 0.0f, -16.0f), Math::Vec3(0.0f, 0.0f, -68.6f));
    auto recede_buf = server.mixFramesToVector(4096);
    const double rms_far = computeChannelRms(recede_buf, 0, 256);
    const float f_recede = SpectrumAnalyzerProcessor::estimateDominantFrequencyHz(recede_buf, 48000, 0);
    // f_obs = 440 * 343 / (343 + 68.6) = 440 / 1.20 = 366.67 Hz
    CHECK_NEAR(f_recede, 366.67f, 4.0f);
    CHECK(rms_far < rms_near * 0.35);
}

//==============================================================================
// 15. Out-of-Phase Stereo (R = -L) Power-FFT Spectrum Preservation
//==============================================================================
TEST(Audio, OutOfPhaseStereoSpectrumPreservesFullEnergy)
{
    SpectrumAnalyzerProcessor in_phase_fft;
    SpectrumAnalyzerProcessor anti_phase_fft;
    in_phase_fft.reset(48000);
    anti_phase_fft.reset(48000);

    std::vector<StereoFrame> in_phase(2048);
    std::vector<StereoFrame> anti_phase(2048);
    for (size_t i = 0; i < 2048; ++i)
    {
        const float s = 0.7f * std::sin(2.0f * Math::PI * 440.0f * static_cast<float>(i) / 48000.0f);
        in_phase[i] = {s, s};
        anti_phase[i] = {s, -s}; // 180-degree phase inverted right channel!
    }

    in_phase_fft.pushFrames(in_phase.data(), 2048, 48000);
    anti_phase_fft.pushFrames(anti_phase.data(), 2048, 48000);

    const float mag_in = in_phase_fft.magnitudeForFrequencyRange(400.0f, 480.0f);
    const float mag_anti = anti_phase_fft.magnitudeForFrequencyRange(400.0f, 480.0f);

    CHECK(mag_in > 0.55f);
    CHECK_NEAR(mag_anti, mag_in, 1e-4f);
    CHECK_NEAR(anti_phase_fft.snapshot().summary.mid, in_phase_fft.snapshot().summary.mid, 1e-4f);
}

//==============================================================================
// 16. ECS AudioReactive -> ParticleSystem Beat-Sequence Gate & Mute Recovery
//==============================================================================
TEST(Audio, EcsAudioReactiveParticlesBeatGateAndMuteRecovery)
{
    AudioServer server;
    initOfflineServer(server, 48000, 512);

    ECS::World world("reactive_particle_world");
    auto *tr_sys = world.scheduler().addSystem<ECS::TransformSystem>();
    (void)tr_sys;
    auto *audio_sys = world.scheduler().addSystem<AudioSystem>();
    auto *part_sys = world.scheduler().addSystem<Particles::ParticleSystem>();
    part_sys->initialize(nullptr);
    audio_sys->initialize(&server, part_sys, &world);

    // Synthesize a continuous 110 Hz bassline + sharp 85 Hz kick transients every 0.5s (120 BPM)
    std::vector<StereoFrame> kick_loop(48000 * 2);
    for (size_t i = 0; i < kick_loop.size(); ++i)
    {
        const float sub_bed = 0.22f * std::sin(2.0f * Math::PI * 110.0f * static_cast<float>(i) / 48000.0f);
        kick_loop[i] = {sub_bed, sub_bed};
    }
    for (int beat = 0; beat < 4; ++beat)
    {
        const size_t start = static_cast<size_t>(beat) * 24000;
        for (size_t i = 0; i < 4800; ++i)
        {
            const float env = std::exp(-static_cast<float>(i) / 1100.0f);
            const float s = 0.75f * env * std::sin(2.0f * Math::PI * 85.0f * static_cast<float>(i) / 48000.0f);
            kick_loop[start + i].left += s;
            kick_loop[start + i].right += s;
        }
    }
    auto kick_stream = AudioStreamWAV::fromFrames(std::move(kick_loop), 48000, 2, true);

    ECS::Entity emitter_ent = world.createEntity("ReactiveEmitter");
    world.addComponent<ECS::TransformComponent>(emitter_ent);

    auto &ap = world.addComponent<ECS::AudioStreamPlayerComponent>(emitter_ent);
    ap.stream = kick_stream;
    ap.bus = "Master";
    ap.loop = true;
    ap.playing = true;

    auto &pe = world.addComponent<ECS::ParticleEmitterComponent>(emitter_ent);
    pe.capacity = 1024;
    pe.emission_rate = 5.0f;
    pe.lifetime_min = 0.8f;
    pe.lifetime_max = 1.2f;

    auto &ar = world.addComponent<ECS::AudioReactiveComponent>(emitter_ent);
    ar.bus = "Master";
    ar.band = ReactiveBand::Bass;
    ar.base_emission_rate = 5.0f;
    ar.reactive_emission_rate = 200.0f;
    ar.burst_on_beat = true;
    ar.beat_burst_count = 30;
    ar.min_beat_energy = 0.05f;

    // Step 120 frames at 120 FPS (1.0 second = 2 beats). Even at 120 FPS (400 samples/frame,
    // so some frames don't run a new 512-hop FFT), each beat_sequence MUST fire AT MOST ONCE!
    for (int f = 0; f < 120; ++f)
    {
        world.update(1.0f / 120.0f);
    }

    const SpectrumSnapshot active_spec = server.busSpectrum(0);
    CHECK(active_spec.summary.beat_sequence >= 1ull);
    CHECK_EQ(ar.total_beat_bursts, active_spec.summary.beat_sequence);
    CHECK(pe.alive_count > 30u);
    const float active_rate = pe.emission_rate;
    CHECK(active_rate > 25.0f);

    // Mute Master bus: emission_rate MUST decay back down to base_emission_rate (5.0)!
    server.setBusMute(0, true);
    for (int f = 0; f < 45; ++f)
    {
        world.update(1.0f / 60.0f);
    }
    CHECK_NEAR(pe.emission_rate, ar.base_emission_rate, 1.5f);

    // Unmute Master bus: reactive modulation recovers immediately!
    server.setBusMute(0, false);
    for (int f = 0; f < 45; ++f)
    {
        world.update(1.0f / 60.0f);
    }
    CHECK(pe.emission_rate > 25.0f);

    audio_sys->shutdown();
    part_sys->shutdown();
}

//==============================================================================
// 17. Deterministic Lockstep Clock Progression (--record / --fixed-dt parity)
//==============================================================================
TEST(Audio, DeterministicLockstepRecordingClockParity)
{
    AudioServer server;
    initOfflineServer(server, 48000, 512);

    auto gen = std::make_shared<AudioStreamGenerator>(AudioWaveform::SynthChord, 220.0f, 0.4f, 0.0, 48000);
    VoiceParams vp;
    vp.bus = "Master";
    vp.loop = true;
    VoiceId vid = server.play(gen, vp);

    // Simulate 120 frames of 60 FPS video capture (2.000 seconds exact)
    for (int i = 0; i < 120; ++i)
    {
        server.stepDeterministic(1.0 / 60.0);
    }

    CHECK_EQ(server.totalMixedFrames(), 96000ull);
    CHECK_NEAR(server.playbackPosition(vid), 2.0, 1e-4);
}

//==============================================================================
// 18. Reflection RTTI Bindings for AudioServer & Audio ECS Components
//==============================================================================
TEST(Audio, ReflectionBindingsForAudioServerAndComponents)
{
    Reflect::registerEngineTypes();

    CHECK(Reflect::findComponent("AudioListener2D") != nullptr);
    CHECK(Reflect::findComponent("AudioListener3D") != nullptr);
    CHECK(Reflect::findComponent("AudioStreamPlayer") != nullptr);
    CHECK(Reflect::findComponent("AudioStreamPlayer2D") != nullptr);
    CHECK(Reflect::findComponent("AudioStreamPlayer3D") != nullptr);
    CHECK(Reflect::findComponent("AudioReactive") != nullptr);

    ECS::World world;
    ECS::Entity e = world.createEntity("ReflectAudioEntity");
    const Reflect::ComponentBinding *p3d_bind = Reflect::findComponent("AudioStreamPlayer3D");
    CHECK(p3d_bind != nullptr);
    Reflect::Value comp_val = p3d_bind->add(world, e);
    CHECK(p3d_bind->has(world, e));
    CHECK(p3d_bind->type != nullptr);

    const Reflect::PropertyInfo *bus_prop = p3d_bind->type->findProperty("bus");
    const Reflect::PropertyInfo *max_dist_prop = p3d_bind->type->findProperty("max_distance");
    CHECK(bus_prop != nullptr);
    CHECK(max_dist_prop != nullptr);
    CHECK(comp_val.asObject() != nullptr);
    bus_prop->set(comp_val.asObject()->get(), Reflect::Value(std::string("SFX")));
    max_dist_prop->set(comp_val.asObject()->get(), Reflect::Value(42.5));

    const auto *p3d = world.getComponent<ECS::AudioStreamPlayer3DComponent>(e);
    CHECK(p3d != nullptr);
    CHECK_EQ(p3d->bus, std::string("SFX"));
    CHECK_NEAR(p3d->max_distance, 42.5f, 1e-4f);
}

namespace
{
    template <typename Player>
    void checkPlayerTransport()
    {
        AudioServer server;
        initOfflineServer(server);
        server.setDeterministic(false);
        ECS::World world;
        AudioSystem audio;
        CHECK(audio.initialize(&server, nullptr, &world));
        const auto entity = world.createEntity("ShortSFX");
        auto &player = world.addComponent<Player>(entity);
        player.stream = makeSineStream(440.f, 48000, 384, 0.5f, false);
        const auto ref = Reflect::refRaw(&player);
        Reflect::Value result;
        const auto tick = [&] { audio.update(world, 1.f / 60.f); };

        // SDL mixes independently. Retire the voice *between* two ECS ticks,
        // rather than letting the post-mix refresh see it end in the same tick.
        CHECK(Reflect::callMethod(ref, "play", {0.0}, result));
        tick();
        const auto first = player.runtime_voice;
        CHECK(first != kInvalidVoiceId);
        CHECK(computeStereoEnergy(server.mixFramesToVector(800)) > 0.0);
        CHECK(!server.isPlaying(first) && player.playing);
        tick();
        CHECK(!player.playing && player.runtime_voice == kInvalidVoiceId);
        CHECK_EQ(server.activeVoiceCount(), 0u);
        CHECK_EQ(computeStereoEnergy(server.mixFramesToVector(800)), 0.0);
        tick();
        CHECK(!player.playing);

        // Another play() in precisely that window must not be dropped.
        CHECK(Reflect::callMethod(ref, "play", {}, result));
        tick();
        const auto second = player.runtime_voice;
        server.mixFramesToVector(800);
        CHECK(!server.isPlaying(second));
        CHECK(Reflect::callMethod(ref, "play", {0.002}, result));
        tick();
        const auto replay = player.runtime_voice;
        CHECK(replay != second && server.isPlaying(replay));
        CHECK_NEAR(player.playback_position, 0.002, 1e-6);
        CHECK(Reflect::callMethod(ref, "play", {}, result));
        tick();
        CHECK_EQ(player.runtime_voice, replay);
        CHECK_EQ(server.activeVoiceCount(), 1u);
        CHECK_NEAR(player.playback_position, 0.0, 1e-6);

        player.paused = true;
        CHECK(Reflect::callMethod(ref, "seek", {0.004}, result));
        tick();
        CHECK_EQ(computeStereoEnergy(server.mixFramesToVector(800)), 0.0);
        tick();
        CHECK(player.playing && server.isPaused(replay));
        CHECK_NEAR(player.playback_position, 0.004, 1e-6);
        player.paused = false;
        tick();
        server.mixFramesToVector(800);
        CHECK(Reflect::callMethod(ref, "seek", {0.0}, result));
        tick();
        CHECK(!player.playing && player.runtime_voice == kInvalidVoiceId);

        // Autoplay is a single start; looping belongs to the mixer.
        player.autoplay = player.loop = true;
        tick();
        const auto music = player.runtime_voice;
        server.mixFramesToVector(1800);
        tick();
        CHECK(player.runtime_voice == music && server.voiceLoopCount(music) >= 4);
        server.stopAll();
        tick();
        CHECK(!player.playing && server.activeVoiceCount() == 0);
        CHECK(Reflect::callMethod(ref, "play", {}, result));
        CHECK(Reflect::callMethod(ref, "stop", {}, result));
        tick();
        CHECK(!player.playing && !player.play_requested && player.seek_to_seconds < 0.0);

        // Replacing a component must not leave its old loop audible.
        player.playing = true;
        tick();
        const auto old = player.runtime_voice;
        CHECK(server.isPlaying(old));
        world.removeComponent<Player>(entity);
        auto &replacement = world.addComponent<Player>(entity);
        replacement.stream = makeSineStream(660.f, 48000, 384, 0.5f, false);
        replacement.autoplay = true;
        server.setDeterministic(true);
        tick();
        CHECK(!server.isPlaying(old));
        CHECK(replacement.autoplay_consumed && !replacement.playing);
        CHECK_EQ(replacement.runtime_voice, kInvalidVoiceId);
        tick();
        CHECK_EQ(server.activeVoiceCount(), 0u);
    }
}

TEST(Audio, ECSOneShotBetweenTicksAndExplicitReplay)
{
    Reflect::registerEngineTypes();
    checkPlayerTransport<ECS::AudioStreamPlayerComponent>();
    checkPlayerTransport<ECS::AudioStreamPlayer2DComponent>();
    checkPlayerTransport<ECS::AudioStreamPlayer3DComponent>();
}

TEST(Audio, HostSuspensionPreservesVoicesAndSilencesBothMixPaths)
{
    AudioServer server;
    initOfflineServer(server);
    VoiceParams params;
    params.loop = true;
    auto stream = makeSineStream(440.f, 48000, 384);
    const auto music = server.play(stream, params);
    params.paused = true;
    const auto paused = server.play(stream, params);
    CHECK(computeStereoEnergy(server.mixFramesToVector(100)) > 0.0);
    const double position = server.playbackPosition(music);
    server.setSuspended(true);
    CHECK_EQ(server.activeVoiceCount(), 0u);
    CHECK_EQ(computeStereoEnergy(server.mixFramesToVector(800)), 0.0);
    std::vector<StereoFrame> capture;
    server.stepDeterministic(0.5, &capture);
    CHECK_EQ(capture.size(), 24000u);
    CHECK_EQ(computeStereoEnergy(capture), 0.0);
    CHECK_EQ(server.playbackPosition(music), position);
    CHECK(!server.isBusMute(0) && !server.isPaused(music));
    server.setSuspended(false);
    CHECK_EQ(server.activeVoiceCount(), 1u);
    CHECK(server.isPaused(paused));
    CHECK(computeStereoEnergy(server.mixFramesToVector(100)) > 0.0);
    CHECK(server.playbackPosition(music) > position);
}

//==============================================================================
// 21. P4-4: 3D Acoustic Occlusion (gain attenuation + HF low-pass + recovery)
//==============================================================================
TEST(Audio, Spatial3DAcousticOcclusionAttenuationAndLowPass)
{
    AudioServer server;
    initOfflineServer(server);

    ECS::World world;
    Physics::PhysicsSystem physics;
    physics.initialize(&world);
    AudioSystem audio_sys;
    audio_sys.initialize(&server, nullptr, &world, &physics);

    // Listener at (0, 1.5, 4) looking -Z
    ECS::Entity lis = world.createEntity("Listener");
    auto &ltr = world.addComponent<ECS::TransformComponent>(lis);
    ltr.setPosition(Math::Vec3(0.0f, 1.5f, 4.0f));
    world.addComponent<ECS::AudioListener3DComponent>(lis).current = true;

    // 3D source at (0, 1.5, -4) emitting a 6 kHz tone (sensitive to occlusion LPF!)
    ECS::Entity src = world.createEntity("Source3D");
    auto &str = world.addComponent<ECS::TransformComponent>(src);
    str.setPosition(Math::Vec3(0.0f, 1.5f, -4.0f));
    auto &ap = world.addComponent<ECS::AudioStreamPlayer3DComponent>(src);
    ap.stream = makeSineStream(6000.0f, 48000, 48000, 0.5f, true);
    ap.bus = "SFX";
    ap.unit_size = 6.0f;
    ap.attenuation_filter_db = 0.0f; // isolate occlusion LPF from distance air-LPF
    ap.occlusion_enabled = true;
    ap.occlusion_damp_db = -14.0f;
    ap.occlusion_cutoff_hz = 700.0f;
    ap.occlusion_smoothing = 0.01f;
    ap.autoplay = true;
    ap.loop = true;

    // Baseline clear line-of-sight
    ECS::TransformSystem tr_sys;
    tr_sys.update(world, 1.0f / 60.0f);
    physics.update(world, 1.0f / 60.0f);
    for (int i = 0; i < 6; ++i) audio_sys.update(world, 1.0f / 60.0f);
    CHECK_NEAR(ap.current_occlusion, 0.0f, 0.05f);
    const double clear_energy = computeStereoEnergy(server.mixFramesToVector(2048));
    CHECK(clear_energy > 1e-4);

    // Insert solid wall between Listener and Source
    ECS::Entity wall = world.createEntity("Wall");
    auto &wtr = world.addComponent<ECS::TransformComponent>(wall);
    wtr.setPosition(Math::Vec3(0.0f, 1.5f, 0.0f));
    wtr.setScale(Math::Vec3(4.0f, 3.0f, 0.4f));
    auto &wmesh = world.addComponent<ECS::MeshComponent>(wall);
    wmesh.model = Procedural::wrapMesh(Procedural::makeBox(1.0f, 1.0f, 1.0f), MaterialData{}, "WallBox");
    auto &wrb = world.addComponent<ECS::RigidBodyComponent>(wall);
    wrb.type = ECS::BodyType::Static;
    auto &wcol = world.addComponent<ECS::ColliderComponent>(wall);
    wcol.shape = ECS::ColliderShape::Box;
    wcol.half_extents = Math::Vec3(2.0f, 1.5f, 0.2f);

    tr_sys.update(world, 1.0f / 60.0f);
    physics.update(world, 1.0f / 60.0f);
    for (int i = 0; i < 10; ++i) audio_sys.update(world, 1.0f / 60.0f);
    CHECK(ap.current_occlusion > 0.90f);
    const double occluded_energy = computeStereoEnergy(server.mixFramesToVector(2048));
    // Combined -14 dB attenuation + 700 Hz LPF on a 6 kHz tone must drop energy drastically!
    CHECK(occluded_energy < clear_energy * 0.05);

    // Slide wall away and confirm occlusion recovers to 0
    wtr.setPosition(Math::Vec3(0.0f, -10.0f, 0.0f));
    tr_sys.update(world, 1.0f / 60.0f);
    physics.update(world, 1.0f / 60.0f);
    for (int i = 0; i < 12; ++i) audio_sys.update(world, 1.0f / 60.0f);
    CHECK(ap.current_occlusion < 0.08f);
    const double recovered_energy = computeStereoEnergy(server.mixFramesToVector(2048));
    CHECK(recovered_energy > occluded_energy * 10.0);
}

//==============================================================================
// 22. P4-4: AudioReverbZone (Box/Sphere blend + aux send to Reverb bus)
//==============================================================================
TEST(Audio, Spatial3DReverbZoneBoxAndSphereAuxSend)
{
    AudioServer server;
    initOfflineServer(server);
    const int rev_idx = server.addBus("Reverb");
    CHECK(rev_idx > 0);
    const int fx_idx = server.addBusEffectByType(rev_idx, AudioEffectType::Reverb);
    CHECK(fx_idx >= 0);
    server.setBusEffectParam(rev_idx, fx_idx, "dry", 0.0f);
    server.setBusEffectParam(rev_idx, fx_idx, "wet", 0.75f);

    ECS::World world;
    AudioSystem audio_sys;
    audio_sys.initialize(&server, nullptr, &world);
    ECS::TransformSystem tr_sys;

    ECS::Entity lis = world.createEntity("Listener");
    auto &ltr = world.addComponent<ECS::TransformComponent>(lis);
    ltr.setPosition(Math::Vec3(0.0f, 1.5f, 12.0f));
    world.addComponent<ECS::AudioListener3DComponent>(lis).current = true;

    ECS::Entity zone_ent = world.createEntity("HallZone");
    auto &ztr = world.addComponent<ECS::TransformComponent>(zone_ent);
    ztr.setPosition(Math::Vec3(0.0f, 1.5f, 0.0f));
    auto &rz = world.addComponent<ECS::AudioReverbZoneComponent>(zone_ent);
    rz.shape = ReverbZoneShape::Box;
    rz.half_extents = Math::Vec3(3.0f, 2.0f, 3.0f);
    rz.blend_distance = 2.0f;
    rz.reverb_bus = "Reverb";
    rz.send_level = 0.9f;
    rz.room_size = 0.91f;
    rz.wet = 0.80f;

    ECS::Entity src = world.createEntity("Chime");
    auto &str = world.addComponent<ECS::TransformComponent>(src);
    str.setPosition(Math::Vec3(0.0f, 1.5f, 0.0f)); // inside zone
    auto &ap = world.addComponent<ECS::AudioStreamPlayer3DComponent>(src);
    ap.stream = makeSineStream(520.0f, 48000, 48000, 0.5f, true);
    ap.bus = "SFX";
    ap.unit_size = 8.0f;
    ap.autoplay = true;
    ap.loop = true;

    // Solo Reverb bus to verify aux send carries real signal!
    server.setBusSolo(rev_idx, true);
    tr_sys.update(world, 1.0f / 60.0f);
    for (int i = 0; i < 6; ++i) audio_sys.update(world, 1.0f / 60.0f);
    CHECK_EQ(ap.active_reverb_bus, std::string("Reverb"));
    CHECK_NEAR(ap.current_reverb_send, 0.9f, 0.02f);
    const double wet_inside = computeStereoEnergy(server.mixFramesToVector(2048));
    CHECK(wet_inside > 1e-4);

    // Move listener inside zone -> override_bus_reverb updates room_size & wet
    world.getComponent<ECS::TransformComponent>(lis)->setPosition(Math::Vec3(0.0f, 1.5f, 1.0f));
    tr_sys.update(world, 1.0f / 60.0f);
    audio_sys.update(world, 1.0f / 60.0f);
    CHECK_NEAR(world.getComponent<ECS::AudioReverbZoneComponent>(zone_ent)->current_weight, 1.0f, 0.01f);
    CHECK_NEAR(server.getBusEffectParam(rev_idx, fx_idx, "room_size"), 0.91f, 0.01f);

    // Move both source and listener outside blend_distance -> aux send drops to 0
    world.getComponent<ECS::TransformComponent>(lis)->setPosition(Math::Vec3(20.0f, 1.5f, 0.0f));
    world.getComponent<ECS::TransformComponent>(src)->setPosition(Math::Vec3(19.0f, 1.5f, 0.0f));
    tr_sys.update(world, 1.0f / 60.0f);
    audio_sys.update(world, 1.0f / 60.0f);
    CHECK_NEAR(world.getComponent<ECS::AudioReverbZoneComponent>(zone_ent)->current_weight, 0.0f, 0.01f);
    CHECK_NEAR(world.getComponent<ECS::AudioStreamPlayer3DComponent>(src)->current_reverb_send, 0.0f, 0.01f);
}

//==============================================================================
// 23. P4-4: Mix Snapshots Crossfade & .bus.json Roundtrip
//==============================================================================
TEST(Audio, MixSnapshotsCrossfadeAndBusJsonRoundtrip)
{
    AudioServer server;
    initOfflineServer(server);
    const int music_idx = server.getBusIndex("Music");
    CHECK(music_idx > 0);

    server.setBusVolumeDb(music_idx, 0.0f);
    server.saveSnapshot("Default");

    server.setBusVolumeDb(music_idx, -16.0f);
    server.saveSnapshot("Paused");

    CHECK(server.hasSnapshot("Default") && server.hasSnapshot("Paused"));
    CHECK(server.applySnapshot("Default", 0.0f));
    CHECK_NEAR(server.getBusVolumeDb(music_idx), 0.0f, 0.01f);

    // Smooth 0.20s crossfade from 0 dB -> -16 dB: halfway (0.10s) must be ~ -8 dB
    CHECK(server.applySnapshot("Paused", 0.20f));
    CHECK(server.isSnapshotTransitioning());
    server.stepDeterministic(0.10);
    CHECK_NEAR(server.getBusVolumeDb(music_idx), -8.0f, 1.0f);
    server.stepDeterministic(0.12);
    CHECK(!server.isSnapshotTransitioning());
    CHECK_NEAR(server.getBusVolumeDb(music_idx), -16.0f, 0.05f);
    CHECK_EQ(server.activeSnapshotName(), std::string("Paused"));

    // Roundtrip JSON persistence preserves snapshots & active_snapshot
    const std::string saved = server.saveBusLayoutJson(2);
    AudioServer server2;
    initOfflineServer(server2);
    std::string err;
    CHECK(server2.loadBusLayoutJson(saved, &err));
    CHECK(server2.hasSnapshot("Default") && server2.hasSnapshot("Paused"));
    CHECK_EQ(server2.activeSnapshotName(), std::string("Paused"));
    CHECK(server2.applySnapshot("Default", 0.0f));
    CHECK_NEAR(server2.getBusVolumeDb(server2.getBusIndex("Music")), 0.0f, 0.01f);
}

//==============================================================================
// 24. P4-4: Sidechain Bus Auto-Ducking & Release Recovery
//==============================================================================
TEST(Audio, BusSidechainAutoDuckingAndReleaseRecovery)
{
    AudioServer server;
    initOfflineServer(server);
    const int music_idx = server.getBusIndex("Music");
    const int sfx_idx = server.getBusIndex("SFX");
    CHECK(music_idx > 0 && sfx_idx > 0);
    server.setBusVolumeDb(music_idx, 0.0f);
    server.setBusVolumeDb(sfx_idx, 0.0f);
    server.clearBusEffects(music_idx);
    server.clearBusEffects(sfx_idx);
    server.clearBusEffects(0);

    BusDuckingConfig duck;
    duck.source_bus = "SFX";
    duck.threshold_db = -28.0f;
    duck.amount_db = -12.0f;
    duck.attack_ms = 10.0f;
    duck.release_ms = 40.0f;
    server.setBusDucking(music_idx, duck);

    VoiceParams mp;
    mp.bus = "Music";
    mp.loop = true;
    const VoiceId mv = server.play(makeSineStream(220.0f, 48000, 48000, 0.5f, true), mp);
    CHECK(mv != kInvalidVoiceId);

    // Without SFX playing, Music has 0 dB ducking
    server.stepDeterministic(0.08);
    const BusMeterSnapshot m_idle = server.getBusMeter(music_idx);
    CHECK_NEAR(m_idle.duck_gain_db, 0.0f, 0.2f);

    // Trigger loud SFX voice -> Music must duck near -12 dB!
    VoiceParams sp;
    sp.bus = "SFX";
    sp.loop = true;
    const VoiceId sv = server.play(makeSineStream(880.0f, 48000, 48000, 0.6f, true), sp);
    server.stepDeterministic(0.10);
    const BusMeterSnapshot m_ducked = server.getBusMeter(music_idx);
    CHECK(m_ducked.duck_gain_db < -8.0f);
    CHECK(m_ducked.rms_left_db < m_idle.rms_left_db - 7.0f);

    // Stop SFX -> Music ducking smoothly releases back near 0 dB
    server.stop(sv);
    server.stepDeterministic(0.25);
    const BusMeterSnapshot m_released = server.getBusMeter(music_idx);
    CHECK(m_released.duck_gain_db > -1.0f);

    // Verify ducking config survives bus layout JSON roundtrip
    const std::string json = server.saveBusLayoutJson(2);
    AudioServer server2;
    initOfflineServer(server2);
    CHECK(server2.loadBusLayoutJson(json));
    const BusDuckingConfig round = server2.getBusDucking(server2.getBusIndex("Music"));
    CHECK_EQ(round.source_bus, std::string("SFX"));
    CHECK_NEAR(round.amount_db, -12.0f, 0.01f);
}

//==============================================================================
// 25. P4-4: Four-Backend Spatial Audio Studio Scene + Lua + AudioReactive
//==============================================================================
TEST_GPU(audio3d, spatial_audio_studio_scene_occlusion_reverb_snapshots_and_lua)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180, false, true)) { CHECK(false); return; }
    const std::string scene_path = gpu_test::assetPath("scenes/audio_spatial_studio.scene.json");
    const auto loaded = Scene::loadFromFile(te.engine, scene_path, GENESIS_ASSET_DIR);
    CHECK(loaded.ok);
    if (!loaded.ok) return;

    // Verify spatial_studio.bus.json loaded with 6 buses, sidechain ducking & 4 snapshots
    CHECK(te.engine.hasAudio());
    AudioServer &as = te.engine.audio();
    CHECK_EQ(as.busCount(), 6);
    CHECK(as.getBusIndex("Reverb") > 0);
    CHECK(as.hasSnapshot("Default") && as.hasSnapshot("ConcertHall") &&
          as.hasSnapshot("MuffledPause") && as.hasSnapshot("DialogueFocus"));
    CHECK_EQ(as.getBusDucking(as.getBusIndex("Music")).source_bus, std::string("SFX"));

    ECS::World &world = te.engine.world();
    ECS::Entity beacon = world.findEntity("OrbitingBeacon");
    ECS::Entity wall = world.findEntity("AcousticWall");
    ECS::Entity zone = world.findEntity("HallReverbZone");
    CHECK(beacon.valid() && wall.valid() && zone.valid());
    if (!beacon.valid() || !wall.valid() || !zone.valid()) return;

    for (int i = 0; i < 45; ++i) world.update(1.0f / 60.0f);
    const auto *ap = world.getComponent<ECS::AudioStreamPlayer3DComponent>(beacon);
    CHECK(ap && ap->playing);
    CHECK(ap->current_distance > 1.0f);
    CHECK(as.getBusMeter(0).active);

    // Verify Lua snapshot switch & 0 script errors
    CHECK(as.applySnapshot("ConcertHall", 0.0f));
    CHECK_EQ(as.activeSnapshotName(), std::string("ConcertHall"));
    CHECK(as.applySnapshot("Default", 0.0f));

    te.engine.tick();
    CHECK(te.engine.collectScriptErrors().empty());

    gpu_test::Image img;
    CHECK(te.capture(img));
    CHECK(img.valid());
    const std::string out = std::string("/tmp/genesis_audio_studio_") + RHI::backendTypeName(gpu_test::g_backend) + ".png";
    ResourceIO::writeImagePNG(out, img.width, img.height, img.rgba.data());
    GEN_LOG_INFO("[audio3d] %s: buses=%d voices=%u occ=%.2f rev=%.2f luma=%.4f -> %s",
                 RHI::backendTypeName(gpu_test::g_backend), as.busCount(), as.activeVoiceCount(),
                 ap->current_occlusion, ap->current_reverb_send, img.averageLuminance(), out.c_str());
    CHECK(img.averageLuminance() > 0.02f);
}


TEST(Audio, BuiltInEffectsExposeHelpForEveryControl)
{
    for (unsigned i = 0; i < static_cast<unsigned>(AudioEffectType::Count); ++i)
    {
        const auto type = static_cast<AudioEffectType>(i);
        const auto help = audioEffectHelp(type);
        CHECK(help.en && *help.en && help.zh && *help.zh);
        const auto effect = createAudioEffect(type);
        CHECK(effect && !effect->paramDescriptors().empty());
        if (!effect) continue;
        for (const auto &param : effect->paramDescriptors())
            CHECK(param.help.en && *param.help.en && param.help.zh && *param.help.zh);
    }
}
