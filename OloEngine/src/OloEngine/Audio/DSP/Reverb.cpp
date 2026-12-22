#include "OloEnginePCH.h"
#include "OloEngine/Audio/DSP/Reverb.h"
#include "OloEngine/Audio/DSP/ReverbModel.h"
#include "OloEngine/Audio/DSP/DelayLine.h"

#include <miniaudio.h>

#include <algorithm>
#include <array>

namespace OloEngine::Audio::DSP
{
    // The model is stereo. A node with another channel count is folded to a stereo
    // input and the wet stereo result is laid out over its speakers (#2072).
    //
    // Both folds are averages per side, so the wet-to-dry ratio at every speaker is the
    // one a stereo device has: a sound that miniaudio spreads over all speakers at gain g
    // enters the model at g, and leaves it at the same level on each of them.
    struct SpeakerLayout
    {
        static constexpr u32 kMaxChannels = MA_MAX_CHANNELS;

        std::array<f32, kMaxChannels> InLeft{};
        std::array<f32, kMaxChannels> InRight{};
        std::array<f32, kMaxChannels> OutLeft{};
        std::array<f32, kMaxChannels> OutRight{};
        u32 Channels = 0;
        u32 Silent = 0; // full-range channels no reverb can be placed on

        static SpeakerLayout For(u32 channels)
        {
            SpeakerLayout layout;
            layout.Channels = std::min(channels, kMaxChannels);
            std::array<ma_channel, kMaxChannels> map{};
            ::ma_channel_map_init_standard(ma_standard_channel_map_default, map.data(), map.size(), layout.Channels);

            for (u32 c = 0; c < layout.Channels; ++c)
            {
                switch (map[c])
                {
                    case MA_CHANNEL_FRONT_LEFT:
                    case MA_CHANNEL_BACK_LEFT:
                    case MA_CHANNEL_SIDE_LEFT:
                    case MA_CHANNEL_FRONT_LEFT_CENTER:
                    case MA_CHANNEL_TOP_FRONT_LEFT:
                    case MA_CHANNEL_TOP_BACK_LEFT:
                        layout.InLeft[c] = layout.OutLeft[c] = 1.0f;
                        break;
                    case MA_CHANNEL_FRONT_RIGHT:
                    case MA_CHANNEL_BACK_RIGHT:
                    case MA_CHANNEL_SIDE_RIGHT:
                    case MA_CHANNEL_FRONT_RIGHT_CENTER:
                    case MA_CHANNEL_TOP_FRONT_RIGHT:
                    case MA_CHANNEL_TOP_BACK_RIGHT:
                        layout.InRight[c] = layout.OutRight[c] = 1.0f;
                        break;
                    case MA_CHANNEL_MONO:
                    case MA_CHANNEL_FRONT_CENTER:
                    case MA_CHANNEL_BACK_CENTER:
                    case MA_CHANNEL_TOP_CENTER:
                    case MA_CHANNEL_TOP_FRONT_CENTER:
                    case MA_CHANNEL_TOP_BACK_CENTER:
                        layout.InLeft[c] = layout.InRight[c] = 1.0f;
                        layout.OutLeft[c] = layout.OutRight[c] = 0.5f;
                        break;
                    case MA_CHANNEL_LFE:
                        break; // no reverb in the subwoofer channel
                    default:
                        ++layout.Silent;
                        break;
                }
            }
            Normalise(layout.InLeft);
            Normalise(layout.InRight);
            return layout;
        }

      private:
        static void Normalise(std::array<f32, kMaxChannels>& weights)
        {
            f32 sum = 0.0f;
            for (const f32 weight : weights)
                sum += weight;
            if (sum > 0.0f)
            {
                for (f32& weight : weights)
                    weight /= sum;
            }
        }
    };

    struct Reverb::ReverbNode
    {
        ma_node_base base{}; // Must be first member
        DelayLine* delayLine = nullptr;
        ReverbModel* reverb = nullptr;
        SpeakerLayout layout;
    };

    // Pre-delay, then the model, in place on interleaved stereo.
    static void ProcessStereo(DelayLine& delay, ReverbModel& reverb, const f32* in, f32* out, u32 frames)
    {
        for (u32 i = 0; i < frames; ++i)
        {
            const f32 left = in[2 * i];
            const f32 right = in[2 * i + 1];
            out[2 * i] = delay.PopSample(0);
            out[2 * i + 1] = delay.PopSample(1);
            delay.PushSample(0, left);
            delay.PushSample(1, right);
        }
        reverb.ProcessReplace(out, out + 1, out, out + 1, static_cast<i64>(frames), 2);
    }

    void ReverbNodeProcessPcmFrames(void* pNode, const float** ppFramesIn, unsigned int* pFrameCountIn,
                                    float** ppFramesOut, unsigned int* pFrameCountOut)
    {
        OLO_PROFILE_FUNCTION();

        auto* node = static_cast<Reverb::ReverbNode*>(pNode);
        const auto* pNodeBase = &node->base;

        // With MA_NODE_FLAG_ALLOW_NULL_INPUT, ppFramesIn may be null, or non-null
        // with individual bus pointers null for disconnected buses.
        if (ppFramesIn == nullptr || ppFramesIn[0] == nullptr)
        {
            const u32 outBuses = ::ma_node_get_output_bus_count(pNodeBase);
            for (u32 oBus = 0; oBus < outBuses; ++oBus)
            {
                ::ma_silence_pcm_frames(ppFramesOut[oBus], *pFrameCountOut, ma_format_f32,
                                        ::ma_node_get_output_channels(pNodeBase, oBus));
            }
            return;
        }

        const f32* in = ppFramesIn[0];
        f32* out = ppFramesOut[0];
        const u32 frames = *pFrameCountIn;
        const SpeakerLayout& layout = node->layout;
        const u32 channels = layout.Channels;

        if (channels == 2)
        {
            ProcessStereo(*node->delayLine, *node->reverb, in, out, frames);
            return;
        }

        constexpr u32 kChunk = 256;
        std::array<f32, 2 * kChunk> stereo; // filled below, one chunk at a time
        for (u32 done = 0; done < frames;)
        {
            const u32 count = std::min(kChunk, frames - done);
            for (u32 i = 0; i < count; ++i)
            {
                const f32* frame = in + static_cast<sizet>(done + i) * channels;
                f32 left = 0.0f;
                f32 right = 0.0f;
                for (u32 c = 0; c < channels; ++c)
                {
                    left += frame[c] * layout.InLeft[c];
                    right += frame[c] * layout.InRight[c];
                }
                stereo[2 * i] = left;
                stereo[2 * i + 1] = right;
            }
            ProcessStereo(*node->delayLine, *node->reverb, stereo.data(), stereo.data(), count);
            for (u32 i = 0; i < count; ++i)
            {
                f32* frame = out + static_cast<sizet>(done + i) * channels;
                for (u32 c = 0; c < channels; ++c)
                    frame[c] = stereo[2 * i] * layout.OutLeft[c] + stereo[2 * i + 1] * layout.OutRight[c];
            }
            done += count;
        }
    }

    static const ma_node_vtable s_ReverbVtable = {
        [](ma_node* pNode, const float** ppFramesIn, ma_uint32* pFrameCountIn, float** ppFramesOut, ma_uint32* pFrameCountOut)
        {
            ReverbNodeProcessPcmFrames(pNode, ppFramesIn, pFrameCountIn, ppFramesOut, pFrameCountOut);
        },
        nullptr,
        1, // 1 input bus (audio)
        1, // 1 output bus
        MA_NODE_FLAG_CONTINUOUS_PROCESSING | MA_NODE_FLAG_ALLOW_NULL_INPUT
    };

    Reverb::Reverb()
        : m_Node(new ReverbNode())
    {
    }

    Reverb::~Reverb()
    {
        Uninitialize();
        delete m_Node;
        m_Node = nullptr;
    }

    bool Reverb::Initialize(ma_engine* engine, ma_node_base* nodeToAttachTo)
    {
        OLO_CORE_ASSERT(!m_Initialized);

        double sampleRate = ::ma_engine_get_sample_rate(engine);
        const u32 numChannels = ::ma_node_get_output_channels(nodeToAttachTo, 0);
        if (numChannels == 0 || numChannels > SpeakerLayout::kMaxChannels)
        {
            OLO_CORE_ERROR("[Reverb] Cannot run on {} output channels", numChannels);
            return false;
        }
        m_Node->layout = SpeakerLayout::For(numChannels);
        if (m_Node->layout.Silent > 0)
        {
            OLO_CORE_WARN("[Reverb] {} of {} output channels have no speaker position: they carry no reverb",
                          m_Node->layout.Silent, numChannels);
        }

        m_DelayLine = std::make_unique<DelayLine>(static_cast<int>(sampleRate) + 1);
        m_RevModel = std::make_unique<ReverbModel>(sampleRate);

        ma_uint32 inChannels[1]{ numChannels };
        ma_uint32 outChannels[1]{ numChannels };
        ma_node_config nodeConfig = ::ma_node_config_init();
        nodeConfig.vtable = &s_ReverbVtable;
        nodeConfig.pInputChannels = inChannels;
        nodeConfig.pOutputChannels = outChannels;
        nodeConfig.initialState = ma_node_state_stopped;

        if (!engine->pResourceManager)
        {
            OLO_CORE_ERROR("[Reverb] Engine has no resource manager");
            return false;
        }
        ma_allocation_callbacks allocationCallbacks = engine->pResourceManager->config.allocationCallbacks;

        ma_result result = ::ma_node_init(&engine->nodeGraph, &nodeConfig, &allocationCallbacks, m_Node);
        if (result != MA_SUCCESS)
        {
            OLO_CORE_ERROR("[Reverb] Node init failed: {}", static_cast<int>(result));
            return false;
        }

        m_DelayLine->SetConfig(2, sampleRate); // the folded stereo signal
        m_DelayLine->SetDelayMs(50);           // Default 50ms pre-delay

        // Assign pointers before starting the node so the audio callback never sees nulls
        m_Node->delayLine = m_DelayLine.get();
        m_Node->reverb = m_RevModel.get();

        result = ::ma_node_attach_output_bus(m_Node, 0, nodeToAttachTo, 0);
        if (result != MA_SUCCESS)
        {
            OLO_CORE_ERROR("[Reverb] Node attach failed: {}", static_cast<int>(result));
            ::ma_node_uninit(m_Node, nullptr);
            return false;
        }

        // Start processing now that pointers and routing are fully set up
        ::ma_node_set_state(m_Node, ma_node_state_started);

        m_Initialized = true;
        return true;
    }

    void Reverb::Uninitialize()
    {
        if (m_Initialized)
        {
            if (m_Node && m_Node->base.vtable != nullptr)
            {
                ::ma_node_uninit(m_Node, nullptr);
            }
        }
        m_Initialized = false;
    }

    ma_node_base* Reverb::GetNode()
    {
        return m_Node ? &m_Node->base : nullptr;
    }

    void Reverb::SetParameter(ReverbParameter parameter, float value)
    {
        switch (parameter)
        {
            case ReverbParameter::PreDelay:
                value = std::clamp(value, 0.0f, m_MaxPreDelay);
                m_DelayLine->SetDelayMs(static_cast<u32>(value));
                break;
            case ReverbParameter::Mode:
                m_RevModel->SetMode(value);
                break;
            case ReverbParameter::RoomSize:
                m_RevModel->SetRoomSize(value);
                break;
            case ReverbParameter::Damp:
                m_RevModel->SetDamp(value);
                break;
            case ReverbParameter::Width:
                m_RevModel->SetWidth(value);
                break;
            case ReverbParameter::Wet:
                m_RevModel->SetWet(value);
                break;
            case ReverbParameter::Dry:
                m_RevModel->SetDry(value);
                break;
            default:
                break;
        }
    }

    float Reverb::GetParameter(ReverbParameter parameter) const
    {
        switch (parameter)
        {
            case ReverbParameter::PreDelay:
                return static_cast<float>(m_DelayLine->GetDelayMs());
            case ReverbParameter::Mode:
                return m_RevModel->GetMode();
            case ReverbParameter::RoomSize:
                return m_RevModel->GetRoomSize();
            case ReverbParameter::Damp:
                return m_RevModel->GetDamp();
            case ReverbParameter::Width:
                return m_RevModel->GetWidth();
            case ReverbParameter::Wet:
                return m_RevModel->GetWet();
            case ReverbParameter::Dry:
                return m_RevModel->GetDry();
            default:
                return 0.0f;
        }
    }
} // namespace OloEngine::Audio::DSP
