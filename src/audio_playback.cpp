#include "audio_playback.h"

#include <Arduino.h>
#include <Audio.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

namespace {
constexpr int audioCore = 1;
constexpr uint32_t snapshotIntervalMs = 25;
Audio playback(I2S_NUM_1);
bool feedingEnabled = true;

struct QueuedCommand {
    void (*invoke)(Audio&, void*);
    void* context;
};

StaticQueue_t commandQueueStorage;
alignas(QueuedCommand) uint8_t commandStorage[sizeof(QueuedCommand)];
QueueHandle_t commandQueue;
StaticSemaphore_t replyStorage;
SemaphoreHandle_t reply;
portMUX_TYPE stateMux = portMUX_INITIALIZER_UNLOCKED;
AudioPlaybackState publishedState;

void publishState() {
    AudioPlaybackState state;
    state.codec = playback.getCodecname();
    state.bitrate = playback.getBitRate();
    state.bufferFilled = playback.inBufferFilled();
    state.bufferCapacity = playback.getInBufferSize();
    state.dmaBacklogRecoveries = playback.m_dmaBacklogRecoveries.load(std::memory_order_relaxed);
    state.duration = playback.getAudioFileDuration();
    state.elapsed = playback.getAudioCurrentTime();
    state.sampleRate = playback.getSampleRate();
    if (state.duration > 1) state.filePosition = playback.getAudioFilePosition();
    state.alacDuration = alacSdDuration();
    state.alacFormat = alacSdPcmFormat();
    state.volume = playback.getVolume();
    state.volumeSteps = playback.getVolumeSteps();
    state.running = playback.isRunning();
    state.muted = playback.getMute();
    state.alacCanSeek = alacSdCanSeek();
    state.alacReadFailed = alacSdReadFailed();
    portENTER_CRITICAL(&stateMux);
    publishedState = state;
    portEXIT_CRITICAL(&stateMux);
}

void playbackTask(void*) {
    uint32_t lastSnapshot = millis();
    for (;;) {
        QueuedCommand command;
        // The wait allows the library's decoder and I2S task to run on this core.
        if (xQueueReceive(commandQueue, &command, 1) == pdTRUE) {
            command.invoke(playback, command.context);
            publishState();
            lastSnapshot = millis();
            xSemaphoreGive(reply);
        }
        if (feedingEnabled) playback.loop();
        const uint32_t now = millis();
        if (now - lastSnapshot >= snapshotIntervalMs) {
            publishState();
            lastSnapshot = now;
        }
    }
}
}

bool startAudioPlaybackTask() {
    commandQueue = xQueueCreateStatic(1, sizeof(QueuedCommand), commandStorage, &commandQueueStorage);
    reply = xSemaphoreCreateBinaryStatic(&replyStorage);
    // Share priority with the library decoder so a long SD read cannot
    // monopolize the core while the I2S DMA buffer needs decoded samples.
    return xTaskCreatePinnedToCore(playbackTask, "audioFeed", 12288, nullptr, 2, nullptr, audioCore) == pdPASS;
}

AudioPlaybackState audioPlaybackState() {
    portENTER_CRITICAL(&stateMux);
    const AudioPlaybackState state = publishedState;
    portEXIT_CRITICAL(&stateMux);
    return state;
}

// Only called by commands running on the playback task.
void setAudioFeeding(bool enabled) {
    feedingEnabled = enabled;
}

void submitAudioCommand(void (*invoke)(Audio&, void*), void* context) {
    const QueuedCommand command = {invoke, context};
    xQueueSend(commandQueue, &command, portMAX_DELAY);
    xSemaphoreTake(reply, portMAX_DELAY);
}
