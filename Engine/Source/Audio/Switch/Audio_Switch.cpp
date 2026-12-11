// The Nintendo Switch's audio (homebrew: libnx's audio renderer, through its driver: audrv). Each of Octave's voices
// is a renderer voice mixed into the stereo output. The renderer plays only from memory registered with it (memory
// pools, 4 KB aligned), so a sound's samples come from one pooled area made at the start (kArenaBytes), carved up
// here (first fit, freed blocks joined to their neighbours). 16-bit PCM only: the renderer has no 8-bit voices (an
// 8-bit sound is left silent, with a warning); a Vorbis sound arrives decoded.
#if PLATFORM_SWITCH

#include "Audio/Audio.h"
#include "Audio/AudioConstants.h"

#include "Assets/SoundWave.h"
#include "Log.h"
#include "Maths.h"

#include "System/Switch/SwitchInclude.h"

#include <malloc.h>
#include <string.h>

namespace
{
    const size_t kArenaBytes = 32 * 1024 * 1024;
    const size_t kBlockAlign = AUDREN_BUFFER_ALIGNMENT;     // (a wave buffer's start: 64 bytes)

    AudioDriver sDriver;
    bool sReady = false;
    uint8_t* sArena = nullptr;
    int sArenaPool = -1;

    AudioDriverWaveBuf sWaveBufs[AUDIO_MAX_VOICES] = {};
    float sSampleRates[AUDIO_MAX_VOICES] = {};
    uint32_t sChannels[AUDIO_MAX_VOICES] = {};
    bool sVoiceUsed[AUDIO_MAX_VOICES] = {};

    // The arena's blocks, in address order, tiling it: offset, size, in use
    struct Block
    {
        size_t mOffset;
        size_t mSize;
        bool mUsed;
    };
    const uint32_t kMaxBlocks = 1024;
    Block sBlocks[kMaxBlocks];
    uint32_t sNumBlocks = 0;

    void* ArenaAlloc(size_t size)
    {
        size = (size + kBlockAlign - 1) & ~(kBlockAlign - 1);
        for (uint32_t i = 0; i < sNumBlocks; ++i)
        {
            Block& b = sBlocks[i];
            if (!b.mUsed && b.mSize >= size)
            {
                if (b.mSize > size && sNumBlocks < kMaxBlocks)
                {
                    memmove(&sBlocks[i + 2], &sBlocks[i + 1], (sNumBlocks - i - 1) * sizeof(Block));
                    sBlocks[i + 1] = { b.mOffset + size, b.mSize - size, false };
                    sNumBlocks++;
                    b.mSize = size;
                }
                b.mUsed = true;
                return sArena + b.mOffset;
            }
        }
        return nullptr;
    }

    void ArenaFree(void* ptr)
    {
        const size_t offset = (uint8_t*)ptr - sArena;
        for (uint32_t i = 0; i < sNumBlocks; ++i)
        {
            if (sBlocks[i].mOffset != offset || !sBlocks[i].mUsed)
            {
                continue;
            }
            sBlocks[i].mUsed = false;
            if (i + 1 < sNumBlocks && !sBlocks[i + 1].mUsed)
            {
                sBlocks[i].mSize += sBlocks[i + 1].mSize;
                memmove(&sBlocks[i + 1], &sBlocks[i + 2], (sNumBlocks - i - 2) * sizeof(Block));
                sNumBlocks--;
            }
            if (i > 0 && !sBlocks[i - 1].mUsed)
            {
                sBlocks[i - 1].mSize += sBlocks[i].mSize;
                memmove(&sBlocks[i], &sBlocks[i + 1], (sNumBlocks - i - 1) * sizeof(Block));
                sNumBlocks--;
            }
            return;
        }
    }

    bool InArena(const void* ptr)
    {
        return sArena != nullptr && (const uint8_t*)ptr >= sArena && (const uint8_t*)ptr < sArena + kArenaBytes;
    }
}

void AUD_Initialize()
{
    static const AudioRendererConfig config =
    {
        .output_rate     = AudioRendererOutputRate_48kHz,
        .num_voices      = AUDIO_MAX_VOICES,
        .num_effects     = 0,
        .num_sinks       = 1,
        .num_mix_objs    = 1,
        .num_mix_buffers = 2,
    };

    if (R_FAILED(audrenInitialize(&config)))
    {
        LogError("Audio: audren could not start");
        return;
    }
    if (R_FAILED(audrvCreate(&sDriver, &config, 2)))
    {
        LogError("Audio: the audio driver could not start");
        audrenExit();
        return;
    }

    sArena = (uint8_t*)memalign(AUDREN_MEMPOOL_ALIGNMENT, kArenaBytes);
    if (sArena != nullptr)
    {
        sArenaPool = audrvMemPoolAdd(&sDriver, sArena, kArenaBytes);
        audrvMemPoolAttach(&sDriver, sArenaPool);
        sBlocks[0] = { 0, kArenaBytes, false };
        sNumBlocks = 1;
    }

    static const uint8_t sinkChannels[2] = { 0, 1 };
    audrvDeviceSinkAdd(&sDriver, AUDREN_DEFAULT_DEVICE_NAME, 2, sinkChannels);
    audrvUpdate(&sDriver);
    audrenStartAudioRenderer();
    sReady = true;
}

void AUD_Shutdown()
{
    if (!sReady)
    {
        return;
    }
    audrvClose(&sDriver);
    audrenExit();
    free(sArena);
    sArena = nullptr;
    sReady = false;
}

void AUD_Update()
{
    if (sReady)
    {
        audrvUpdate(&sDriver);
    }
}

static void SetMix(uint32_t voiceIndex, float left, float right)
{
    if (sChannels[voiceIndex] == 2)
    {
        audrvVoiceSetMixFactor(&sDriver, voiceIndex, left, 0, 0);
        audrvVoiceSetMixFactor(&sDriver, voiceIndex, 0.0f, 0, 1);
        audrvVoiceSetMixFactor(&sDriver, voiceIndex, 0.0f, 1, 0);
        audrvVoiceSetMixFactor(&sDriver, voiceIndex, right, 1, 1);
    }
    else
    {
        audrvVoiceSetMixFactor(&sDriver, voiceIndex, left, 0, 0);
        audrvVoiceSetMixFactor(&sDriver, voiceIndex, right, 0, 1);
    }
}

void AUD_Play(
    uint32_t voiceIndex,
    SoundWave* soundWave,
    float volume,
    float pitch,
    bool loop,
    float startTime,
    bool spatial,
    uint32_t maxFrames)
{
    if (!sReady || voiceIndex >= AUDIO_MAX_VOICES || soundWave->GetWaveData() == nullptr)
    {
        return;
    }
    if (soundWave->GetBitsPerSample() != 16)
    {
        LogWarning("Audio: %s is 8-bit: the Switch plays 16-bit sounds only", soundWave->GetName().c_str());
        return;
    }
    if (!InArena(soundWave->GetWaveData()))
    {
        LogWarning("Audio: %s isn't in the audio memory pool", soundWave->GetName().c_str());
        return;
    }

    const uint32_t channels = soundWave->GetNumChannels();
    const uint32_t frames = soundWave->GetNumSamples() / glm::max(channels, 1u);

    if (sVoiceUsed[voiceIndex])
    {
        audrvVoiceStop(&sDriver, voiceIndex);
        audrvVoiceDrop(&sDriver, voiceIndex);
    }
    audrvVoiceInit(&sDriver, voiceIndex, channels, PcmFormat_Int16, soundWave->GetSampleRate());
    audrvVoiceSetDestinationMix(&sDriver, voiceIndex, AUDREN_FINAL_MIX_ID);
    sVoiceUsed[voiceIndex] = true;
    sChannels[voiceIndex] = channels;
    sSampleRates[voiceIndex] = float(soundWave->GetSampleRate());

    const float v = spatial ? 0.0f : volume;
    SetMix(voiceIndex, v, v);
    audrvVoiceSetPitch(&sDriver, voiceIndex, pitch);

    AudioDriverWaveBuf& wb = sWaveBufs[voiceIndex];
    wb = {};
    wb.data_raw = soundWave->GetWaveData();
    wb.size = soundWave->GetWaveDataSize();
    wb.start_sample_offset = glm::clamp(int32_t(startTime * soundWave->GetSampleRate()), 0, int32_t(frames));
    wb.end_sample_offset = int32_t(frames);
    wb.is_looping = loop;
    // A scheduled stop within the sound's first pass: the buffer ends there, not looping
    if (maxFrames != 0 && maxFrames <= frames)
    {
        wb.end_sample_offset = int32_t(maxFrames);
        wb.is_looping = false;
    }
    armDCacheFlush((void*)wb.data_raw, wb.size);
    audrvVoiceAddWaveBuf(&sDriver, voiceIndex, &wb);
    audrvVoiceStart(&sDriver, voiceIndex);
}

void AUD_Stop(uint32_t voiceIndex)
{
    if (sReady && voiceIndex < AUDIO_MAX_VOICES && sVoiceUsed[voiceIndex])
    {
        audrvVoiceStop(&sDriver, voiceIndex);
    }
}

bool AUD_IsPlaying(uint32_t voiceIndex)
{
    if (!sReady || voiceIndex >= AUDIO_MAX_VOICES || !sVoiceUsed[voiceIndex])
    {
        return false;
    }
    // (its buffer's state: just added, the voice itself may not say it's playing yet)
    const AudioDriverWaveBufState state = sWaveBufs[voiceIndex].state;
    return state == AudioDriverWaveBufState_Waiting || state == AudioDriverWaveBufState_Queued ||
        state == AudioDriverWaveBufState_Playing;
}

void AUD_SetVolume(uint32_t voiceIndex, float leftVolume, float rightVolume)
{
    if (sReady && voiceIndex < AUDIO_MAX_VOICES && sVoiceUsed[voiceIndex])
    {
        SetMix(voiceIndex, leftVolume, rightVolume);
    }
}

void AUD_SetPitch(uint32_t voiceIndex, float pitch)
{
    if (sReady && voiceIndex < AUDIO_MAX_VOICES && sVoiceUsed[voiceIndex])
    {
        audrvVoiceSetPitch(&sDriver, voiceIndex, pitch);
    }
}

uint8_t* AUD_AllocWaveBuffer(uint32_t size)
{
    uint8_t* buffer = sArena ? (uint8_t*)ArenaAlloc(size) : nullptr;
    if (buffer == nullptr)
    {
        LogWarning("Audio: no room for a %u-byte sound in the audio memory pool", size);
        buffer = (uint8_t*)memalign(kBlockAlign, size);     // (kept, but silent: AUD_Play wants the pool's)
    }
    return buffer;
}

void AUD_FreeWaveBuffer(void* buffer)
{
    if (buffer == nullptr)
    {
        return;
    }
    if (InArena(buffer))
    {
        ArenaFree(buffer);
    }
    else
    {
        free(buffer);
    }
}

void AUD_ProcessWaveBuffer(SoundWave* soundWave)
{
    if (soundWave->GetWaveData() != nullptr)
    {
        armDCacheFlush(soundWave->GetWaveData(), soundWave->GetWaveDataSize());
    }
}

// Streaming voices are not implemented on the Switch yet.
uint32_t AUD_OpenStream(uint32_t sampleRate, uint32_t numChannels) { return 0; }
void AUD_CloseStream(uint32_t streamId) {}
void AUD_QueueStreamData(uint32_t streamId, const uint8_t* data, uint32_t size) {}
uint64_t AUD_GetStreamPlayedFrames(uint32_t streamId) { return 0; }
void AUD_SetStreamPaused(uint32_t streamId, bool paused) {}
void AUD_SetStreamVolume(uint32_t streamId, float volume) {}
void AUD_FlushStream(uint32_t streamId) {}

#endif
