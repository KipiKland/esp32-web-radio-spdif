#include "audio_playback.h"

#include <Arduino.h>
#include <Audio.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <memory>
#include <strings.h>
#include <tinyxml2.h>
#include "serial_diagnostics.h"
#include <esp_timer.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

static bool connectRadioStation(Audio& audio, const char* stationUrl);

namespace {
constexpr int audioCore = 1;
constexpr uint32_t snapshotIntervalMs = 25;
Audio playback(I2S_NUM_1);
bool feedingEnabled = true;
const char* radioPlaylistFailure = nullptr;
constexpr char noPlayablePlaylistStream[] = "No stream in the playlist worked";

bool downloadRadioPlaylist(Audio& audio, const char* stationUrl);

constexpr size_t maxPlaylistBytes = 64 * 1024;
constexpr uint32_t playlistBodyTimeoutMs = 8000;

bool isHttpUrl(const String& url) {
    const char* text = url.c_str();
    const size_t schemeSize = strncasecmp(text, "https://", 8) == 0 ? 8 :
                              strncasecmp(text, "http://", 7) == 0 ? 7 : 0;
    return schemeSize && strcspn(text + schemeSize, "/?#") != 0;
}

String playlistUrlPath(const String& url) {
    String path = url.substring(0, strcspn(url.c_str(), "?#"));
    path.toLowerCase();
    if (path.endsWith("/")) path.remove(path.length() - 1);
    return path;
}

String normalizeHttpPath(const String& url) {
    const char* text = url.c_str();
    const size_t hostStart = url.indexOf("://") + 3;
    const size_t hostEnd = hostStart + strcspn(text + hostStart, "/?");
    if (text[hostEnd] != '/') return url;
    const size_t pathEnd = hostEnd + strcspn(text + hostEnd, "?");
    String normalized = url.substring(0, hostEnd);
    for (size_t begin = hostEnd + 1; begin <= pathEnd;) {
        const size_t next = begin + strcspn(text + begin, "/?");
        const size_t length = next - begin;
        const bool last = next == pathEnd;
        if (length == 2 && text[begin] == '.' && text[begin + 1] == '.') {
            if (normalized.length() > hostEnd) normalized.remove(normalized.lastIndexOf('/'));
            if (last) normalized += '/';
        } else if (length == 1 && text[begin] == '.') {
            if (last) normalized += '/';
        } else {
            normalized += '/';
            normalized.concat(text + begin, length);
        }
        begin = next + 1;
    }
    normalized += url.substring(pathEnd);
    return normalized;
}

String resolvePlaylistUrl(const String& base, String reference) {
    reference.trim();
    const int fragment = reference.indexOf('#');
    if (fragment >= 0) reference.remove(fragment);
    if (reference.isEmpty()) return {};
    // Spaces, backslashes and control characters must be URI-escaped.
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(reference.c_str()); *p; ++p) {
        if (*p <= ' ' || *p == 0x7f || *p == '\\') return {};
    }
    if (isHttpUrl(reference)) {
        const int colon = reference.indexOf(':');
        String scheme = reference.substring(0, colon);
        scheme.toLowerCase();
        return normalizeHttpPath(scheme + reference.substring(colon));
    }
    const int colon = reference.indexOf(':');
    if ((colon >= 0 && size_t(colon) < strcspn(reference.c_str(), "/?")) || !isHttpUrl(base)) return {};

    const int authorityStart = base.indexOf("://") + 3;
    const size_t authorityEnd = authorityStart + strcspn(base.c_str() + authorityStart, "/?#");
    if (reference.startsWith("//")) {
        return resolvePlaylistUrl({}, base.substring(0, authorityStart - 2) + reference);
    }
    if (reference.startsWith("/")) return normalizeHttpPath(base.substring(0, authorityEnd) + reference);
    String path = base.substring(0, strcspn(base.c_str(), "?#"));
    if (reference.startsWith("?")) return path + reference;
    if (path.length() == authorityEnd) return normalizeHttpPath(path + "/" + reference);
    path.remove(path.lastIndexOf('/') + 1);
    return normalizeHttpPath(path + reference);
}

class PlaylistDownloadBuffer final : public Stream {
public:
    explicit PlaylistDownloadBuffer(char* buffer) : data(buffer), started(millis()) {}
    using Print::write;
    size_t write(uint8_t byte) override { return write(&byte, 1); }
    size_t write(const uint8_t* bytes, size_t count) override {
        if (playback.cancelRadioRead.load(std::memory_order_relaxed) ||
            count > maxPlaylistBytes - size || millis() - started >= playlistBodyTimeoutMs) return 0;
        memcpy(data + size, bytes, count);
        size += count;
        data[size] = '\0';
        return count;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    size_t size = 0;
private:
    char* data;
    uint32_t started;
};

bool downloadPlaylist(String& url, PlaylistDownloadBuffer& body) {
    // Handle redirects explicitly so relative entries use the final URL and
    // the connection can switch between plain HTTP and TLS.
    for (unsigned redirects = 0; redirects <= 4; ++redirects) {
        if (playback.cancelRadioRead.load(std::memory_order_relaxed)) return false;
        NetworkClient tcp;
        NetworkClientSecure tls;
        // Match the existing radio stream client's certificate policy.
        tls.setInsecure();
        tls.setHandshakeTimeout(6);
        NetworkClient& client = url.startsWith("https://") ? static_cast<NetworkClient&>(tls) : tcp;
        HTTPClient http;
        http.setReuse(false);
        http.setUserAgent("Mozilla/5.0 (X11; Linux x86_64) Chrome/146.0.0.0 Safari/537.36");
        http.setConnectTimeout(3500);
        http.setTimeout(3500);
        if (!http.begin(client, url)) return false;
        http.addHeader("Accept", "*/*");
        const int code = http.GET();
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
            const String redirect = resolvePlaylistUrl(url, http.getLocation());
            if (!isHttpUrl(redirect) || redirect == url) return false;
            url = redirect;
            continue;
        }
        if (code != HTTP_CODE_OK) return false;
        // Once identified as a playlist, require a complete body.
        // Some servers label playlist files audio/mpeg or omit Content-Type.
        const int length = http.getSize();
        if (length > int(maxPlaylistBytes) || http.writeToStream(&body) <= 0 ||
            (length >= 0 && body.size != static_cast<size_t>(length))) {
            return false;
        }
        return true;
    }
    return false;
}

struct QueuedCommand {
    void (*invoke)(Audio&, void*);
    void* context;
};

StaticQueue_t commandQueueStorage;
alignas(QueuedCommand) uint8_t commandStorage[sizeof(QueuedCommand)];
QueueHandle_t commandQueue;
TaskHandle_t audioFeedTask = nullptr;
StaticSemaphore_t replyStorage;
SemaphoreHandle_t reply;
portMUX_TYPE stateMux = portMUX_INITIALIZER_UNLOCKED;
AudioPlaybackState publishedState;
// Feed-task state, published with the regular audio snapshot. No allocations
// or extra task on the decoder core. Counters reset on a new source or seek.
struct BufferMonitor {
    BufferMetrics result;
    PlaybackBuffer::Protection protection;
    uint32_t lastSample = 0, lastFeed = 0, progressAt = 0, incoming = 0;
    uint32_t rateAt = 0, consumed = 0, recentReadUs = 0, peakAt = 0;
    uint32_t initialWaits = 0;
    bool alac = false, active = false;
};
BufferMonitor monitor;

void resetMonitor(bool local, bool alac) {
    monitor = {};
    monitor.alac = alac;
    monitor.initialWaits = playback.decoderWaits.load(std::memory_order_relaxed);
    playback.localReadPeak = 0;
    playback.timeLocalReads = local && !alac;
    setAlacTiming(local && alac);
    takeAlacReadPeak();
}

// One overwriteable slot. A switch while DNS/TLS is blocked replaces the
// pending URL without retaining pointers into the UI's station list.
struct RadioRequest {
    uint32_t id, started;
    bool unstable, established;
    char url[radioUrlCapacity];
};
RadioRequest pendingRadio{};
uint32_t activeRadio = 0; // Feed task only
std::atomic<uint32_t> downloadingPlaylist{0};
std::atomic<bool> radioWork{false};
int pendingVolume = -1, pendingMute = -1;

void serviceRadioWork() {
    static RadioRequest request;
    portENTER_CRITICAL(&stateMux);
    request = pendingRadio;
    if (request.id) playback.cancelRadioRead.store(false, std::memory_order_relaxed);
    pendingRadio.id = 0;
    const int volume = pendingVolume, mute = pendingMute;
    // Keep the requested settings visible during a potentially slow connect.
    if (volume >= 0) publishedState.volume = volume;
    if (mute >= 0) publishedState.muted = mute;
    pendingVolume = pendingMute = -1;
    radioWork.store(false, std::memory_order_relaxed);
    portEXIT_CRITICAL(&stateMux);
    if (request.id) {
        playback.stopSong();
        playback.clearM3uTrial();
        radioPlaylistFailure = nullptr;
        activeRadio = request.url[0] ? request.id : 0;
        resetMonitor(false, false);
        playback.unstableRadio = request.unstable;
        playback.radioAttemptAt = request.started;
        playback.radioRecovery = request.established;
    }
    if (volume >= 0) playback.setVolume(volume);
    if (mute >= 0) playback.setMute(mute);
    if (request.id && activeRadio && !playback.cancelRadioRead.load(std::memory_order_relaxed)) {
        playback.setOutputSampleRate(Audio::SR_48000);
        connectRadioStation(playback, request.url);
        // No decoding of the new URL until playback.loop() runs.
        playback.waitingForRadioPcm.store(true, std::memory_order_release);
    }
}

void measureBuffers(AudioPlaybackState& state) {
    using namespace PlaybackBuffer;
    auto& m = monitor;
    auto& b = m.result;
    const uint32_t now = millis();
    const bool sd = !activeRadio;
    b.block = playback.inputBlock();
    b.prefill = playback.prefillTarget;
    b.decoderWaits = playback.decoderWaits.load(std::memory_order_relaxed) - m.initialWaits;
    const uint32_t words = playback.pcmWords.load(std::memory_order_relaxed);
    const uint32_t capacity = playback.pcmCapacity();
    b.pcmPercent = capacity ? words * 100 / capacity : 0;
    // Decoded samples are always interleaved stereo, including mono sources.
    const uint32_t rate = state.i2sOutputRate;
    b.pcmMs = rate ? words * 500 / rate : 0;
    const uint32_t freeDesc = playback.m_dmaFreeDesc.load(std::memory_order_relaxed);
    const uint32_t slots = playback.settings.DMA_DESC_NUM;
    b.dmaMs = rate && freeDesc < slots ? (slots - freeDesc) * playback.settings.DMA_FRAME_NUM * 1000 / rate : 0;
    const bool active = state.running && feedingEnabled && (sd ? !state.sdDrained : state.radioPcm);
    if (!active || !m.active) {
        m.progressAt = m.rateAt = m.lastSample = now;
        m.incoming = state.incomingBytes;
        m.consumed = state.consumedBytes;
        m.lastFeed = 0;
        m.active = active;
        m.protection = {};
    }
    if (!active || state.sdBuffered) {
        b.pressure = Normal;
        state.buffers = b;
        return;
    }
    const uint32_t dt = now - m.lastSample;
    m.lastSample = now;
    const uint32_t filled = min(state.bufferFilled, state.bufferCapacity);
    const uint32_t percent = state.bufferCapacity ? filled * 100 / state.bufferCapacity : 0;
    if (!sd) {
        // A full ring deliberately applies TCP backpressure. Exclude that time.
        if (percent >= 95) m.progressAt = now;
        b.longestGapMs = max(b.longestGapMs, now - m.progressAt);
        if (m.incoming != state.incomingBytes) m.progressAt = now;
        m.incoming = state.incomingBytes;
    } else {
        const uint32_t peak = m.alac ? takeAlacReadPeak() : playback.localReadPeak;
        playback.localReadPeak = 0;
        b.peakReadUs = max(b.peakReadUs, peak);
        if (now - m.peakAt >= 1000) {
            m.recentReadUs /= 2;
            m.peakAt = now;
        }
        m.recentReadUs = max(m.recentReadUs, peak);
    }
    const uint32_t elapsed = now - m.rateAt;
    if (elapsed >= 500) {
        const uint32_t measured = uint64_t(state.consumedBytes - m.consumed) * 1000 / elapsed;
        if (measured) b.bytesPerSec = b.bytesPerSec ? (3 * b.bytesPerSec + measured) / 4 : measured;
        m.consumed = state.consumedBytes;
        m.rateAt = now;
    }
    // ALAC's virtual WAV header describes the actual PCM input byte rate.
    if (!sd || m.alac || !b.bytesPerSec) {
        const uint32_t bits = state.bitrate ? state.bitrate : playback.icyBitrate;
        if (bits) b.bytesPerSec = bits / 8;
    }
    const uint32_t ms = reserveMs(filled, b.block, b.bytesPerSec);
    const Pressure raw = sd ? sdPressure(percent, ms, m.recentReadUs / 1000)
                            : radioPressure(ms);
    if (raw >= Critical) b.criticalMs += dt;
    m.protection.update(raw, now, sd);
    b.pressure = m.protection.level;
    if (!sd && (b.decoderWaits || b.criticalMs >= 2000)) playback.unstableRadio = true;
    state.buffers = b;
}

void publishState() {
    AudioPlaybackState state;
    state.radioRequest = activeRadio;
    state.radioPlaylistTrial = playback.m3uTrialActive();
    state.radioPcm = activeRadio && radioPcmReceived();
    state.codec = playback.getCodecname();
    state.radioPlaylistFailure = playback.m3uExhausted ? noPlayablePlaylistStream : radioPlaylistFailure;
    state.bitrate = playback.getBitRate();
    state.bufferFilled = playback.inBufferFilled();
    state.bufferCapacity = playback.getInBufferSize();
    state.incomingBytes = playback.incomingBytes();
    state.consumedBytes = playback.consumedBytes();
    state.inputUnderruns = playback.inputUnderruns.load(std::memory_order_relaxed);
    state.readCount = playback.localReadCount;
    state.readMicros = playback.localReadMicros;
    state.readBytes = playback.localReadBytes;
    state.dmaBacklogRecoveries = playback.m_dmaBacklogRecoveries.load(std::memory_order_relaxed);
    // The audio worker is the sole publisher. Keep the last observed recovery
    // time even when the dashboard is disabled or the USB port is closed.
    state.dmaRecoveryUptimeSeconds = publishedState.dmaRecoveryUptimeSeconds;
    if (state.dmaBacklogRecoveries != publishedState.dmaBacklogRecoveries) {
        state.dmaRecoveryUptimeSeconds = esp_timer_get_time() / 1000000;
    }
    state.duration = playback.getAudioFileDuration();
    state.elapsed = playback.getAudioCurrentTime();
    state.sampleRate = playback.getSampleRate();
    state.bitsPerSample = playback.getBitsPerSample();
    state.i2sOutputRate = playback.m_lastI2sOutputRate.load(std::memory_order_acquire);
    state.i2sClockResult = playback.m_lastI2sClockResult.load(std::memory_order_relaxed);
    state.i2sEnableResult = playback.m_lastI2sEnableResult.load(std::memory_order_relaxed);
    if (state.duration > 1) state.filePosition = playback.getAudioFilePosition();
    state.alacDuration = alacSdDuration();
    state.alacFormat = alacSdPcmFormat();
    state.volume = playback.getVolume();
    state.volumeSteps = playback.getVolumeSteps();
    state.sdReadMisses = playback.sdReadMisses;
    state.sdBuffered = playback.sdBuffered();
    state.sdDrained = playback.sdDrained;
    state.running = playback.isRunning() || playback.m3uTrialActive();
    state.muted = playback.getMute();
    state.alacCanSeek = alacSdCanSeek();
    state.alacReadFailed = alacSdReadFailed();
    state.sdSampleRateRejected = playback.sdSampleRateRejected.load(std::memory_order_acquire);
    measureBuffers(state);
    portENTER_CRITICAL(&stateMux);
    publishedState = state;
    portEXIT_CRITICAL(&stateMux);
}

void playbackTask(void*) {
    uint32_t lastSnapshot = millis();
    for (;;) {
        QueuedCommand command;
        // The wait allows the library's decoder and I2S task to run on this core.
        const uint32_t beforeWait = monitor.active ? micros() : 0;
        if (xQueueReceive(commandQueue, &command, 1) == pdTRUE) {
            command.invoke(playback, command.context);
            publishState();
            lastSnapshot = millis();
            xSemaphoreGive(reply);
        } else if (beforeWait) {
            monitor.result.maxWakeUs = max(monitor.result.maxWakeUs, uint32_t(micros() - beforeWait));
        }
        if (radioWork.load(std::memory_order_acquire)) {
            serviceRadioWork();
            publishState();
            lastSnapshot = millis();
            // Don't feed a superseded stream, even for a single iteration.
            if (radioWork.load(std::memory_order_acquire)) continue;
        }
        if (feedingEnabled) {
            if (monitor.active) {
                const uint32_t tick = millis();
                if (monitor.lastFeed) monitor.result.maxFeedMs = max(monitor.result.maxFeedMs, tick - monitor.lastFeed);
                monitor.lastFeed = tick;
            }
            // One extra pass only after a productive, short HTTP stream read.
            // Never spin on an empty socket or bypass the next scheduler wait.
            const bool burst = activeRadio && monitor.active && monitor.result.pressure >= PlaybackBuffer::Low
                && playback.canBurstRead();
            const uint32_t before = burst ? playback.incomingBytes() : 0;
            const uint32_t started = burst ? micros() : 0;
            playback.loop();
            if (burst && playback.incomingBytes() != before && micros() - started < 750 &&
                !radioWork.load(std::memory_order_acquire) && playback.canBurstRead()) playback.loop();
        }
        const uint32_t now = millis();
        if (now - lastSnapshot >= snapshotIntervalMs) {
            publishState();
            lastSnapshot = now;
        }
    }
}
}

uint32_t requestRadioStream(const char* url, bool unstable, bool established) {
    static uint32_t sequence = 0; // Main loop is the sole producer.
    if (!++sequence) ++sequence;
    portENTER_CRITICAL(&stateMux);
    playback.cancelRadioRead.store(true, std::memory_order_relaxed);
    pendingRadio.id = sequence;
    pendingRadio.started = millis();
    pendingRadio.unstable = unstable;
    pendingRadio.established = established;
    strlcpy(pendingRadio.url, url ? url : "", sizeof(pendingRadio.url));
    radioWork.store(true, std::memory_order_release);
    portEXIT_CRITICAL(&stateMux);
    return sequence;
}

// Called inside the synchronous stop command before handing ownership to SD.
void discardRadioRequest() {
    portENTER_CRITICAL(&stateMux);
    playback.cancelRadioRead.store(false, std::memory_order_relaxed);
    pendingRadio.id = 0;
    portEXIT_CRITICAL(&stateMux);
    activeRadio = 0;
    resetMonitor(false, false);
    radioPlaylistFailure = nullptr;
}

void requestRadioVolume(uint8_t volume) {
    portENTER_CRITICAL(&stateMux);
    pendingVolume = volume;
    radioWork.store(true, std::memory_order_release);
    portEXIT_CRITICAL(&stateMux);
}

void requestRadioMute(bool muted) {
    portENTER_CRITICAL(&stateMux);
    pendingMute = muted;
    radioWork.store(true, std::memory_order_release);
    portEXIT_CRITICAL(&stateMux);
}

bool radioPlaylistDownloading(uint32_t request) {
    return downloadingPlaylist.load(std::memory_order_acquire) == request;
}

bool radioPcmReceived() {
    return !playback.waitingForRadioPcm.load(std::memory_order_acquire);
}

void startLocalMonitoring(bool alac) {
    resetMonitor(true, alac);
}

uint32_t audioFeedStackFree() {
    return audioFeedTask ? uxTaskGetStackHighWaterMark(audioFeedTask) : 0;
}

bool startAudioPlaybackTask() {
    playback.sdSampleRateLimit = MAX_SD_SAMPLE_RATE;
    playback.m3uDiagnostic = recordM3uDiagnostic;
    playback.m3uDownload = downloadRadioPlaylist;
    commandQueue = xQueueCreateStatic(1, sizeof(QueuedCommand), commandStorage, &commandQueueStorage);
    reply = xSemaphoreCreateBinaryStatic(&replyStorage);
    // Share priority with the library decoder so a long SD read cannot
    // monopolize the core while the I2S DMA buffer needs decoded samples.
    return xTaskCreatePinnedToCore(playbackTask, "audioFeed", 12288, nullptr, 2, &audioFeedTask, audioCore) == pdPASS;
}

AudioPlaybackState audioPlaybackState() {
    portENTER_CRITICAL(&stateMux);
    AudioPlaybackState state = publishedState;
    if (pendingVolume >= 0) state.volume = pendingVolume;
    if (pendingMute >= 0) state.muted = pendingMute;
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


namespace {
enum class PlaylistResult { Invalid, Empty, Ready, Hls, Memory };

bool queuePlaylistEntry(Audio& audio, const String& base, const String& entry, unsigned& count) {
    const String resolved = resolvePlaylistUrl(base, entry);
    if (!isHttpUrl(resolved) || resolved.length() > 2048) return true;
    if (!audio.enqueueM3uUrl(resolved.c_str())) return false;
    ++count;
    return true;
}

PlaylistResult queueM3u(Audio& audio, const String& url, const char* start, const char* end) {
    unsigned count = 0;
    for (const char* line = start; line < end;) {
        const char* next = line + strcspn(line, "\r\n");
        const char* entryStart = line;
        line = next == end ? end : next + 1;
        if (next - entryStart > 2048) continue;
        String entry(entryStart, next - entryStart);
        entry.trim();
        if (entry.isEmpty()) continue;
        if (strncasecmp(entry.c_str(), "#EXT-X-", 7) == 0) return PlaylistResult::Hls;
        if (entry.startsWith("#")) continue;
        if (entry.startsWith("<")) return PlaylistResult::Invalid;
        if (!queuePlaylistEntry(audio, url, entry, count)) return PlaylistResult::Memory;
    }
    return count ? PlaylistResult::Ready : PlaylistResult::Empty;
}

bool isXspfElement(const tinyxml2::XMLElement& element, const char* name) {
    const char* qualifiedName = element.Name();
    const char* colon = strchr(qualifiedName, ':');
    if (strcmp(colon ? colon + 1 : qualifiedName, name) != 0) return false;

    String declaration = "xmlns";
    if (colon) {
        declaration += ':';
        declaration.concat(qualifiedName, colon - qualifiedName);
    }
    for (auto node = static_cast<const tinyxml2::XMLNode*>(&element); node; node = node->Parent()) {
        const auto* ancestor = node->ToElement();
        if (!ancestor) continue;
        const char* uri = ancestor->Attribute(declaration.c_str());
        if (uri) return strcmp(uri, "http://xspf.org/ns/0/") == 0;
    }
    return false;
}

String xspfBase(const tinyxml2::XMLElement& element, const String& inherited) {
    const char* base = element.Attribute("xml:base");
    return base && *base ? resolvePlaylistUrl(inherited, base) : inherited;
}

PlaylistResult queueXspf(Audio& audio, const String& url, const char* start, size_t size) {
    // Bound DOM allocations. TinyXML2 copies the input and allocates pools
    // for elements and attributes before the first stream opens.
    size_t markup = 0;
    for (const char* p = start; p < start + size; ++p) {
        if (*p == '<') ++markup;
    }
    if (markup > 640 || ESP.getMaxAllocHeap() < size + 1 ||
        ESP.getFreeHeap() < size + markup * 192 + 16 * 1024) return PlaylistResult::Memory;
    if (strstr(start, "<!DOCTYPE")) return PlaylistResult::Invalid;

    tinyxml2::XMLDocument document;
    if (document.Parse(start, size) != tinyxml2::XML_SUCCESS) return PlaylistResult::Invalid;
    const auto* root = document.RootElement();
    if (!root || !isXspfElement(*root, "playlist")) return PlaylistResult::Invalid;
    const String rootBase = xspfBase(*root, url);
    const auto* list = root->FirstChildElement();
    for (; list && !isXspfElement(*list, "trackList"); list = list->NextSiblingElement()) {}
    if (!list) return PlaylistResult::Invalid;
    const String listBase = xspfBase(*list, rootBase);

    unsigned count = 0;
    for (const auto* track = list->FirstChildElement(); track; track = track->NextSiblingElement()) {
        if (!isXspfElement(*track, "track")) continue;
        const String trackBase = xspfBase(*track, listBase);
        for (const auto* location = track->FirstChildElement(); location; location = location->NextSiblingElement()) {
            if (!isXspfElement(*location, "location") || location->FirstChildElement()) continue;
            String entry;
            for (const auto* node = location->FirstChild(); node; node = node->NextSibling()) {
                const auto* text = node->ToText();
                if (text && strlen(text->Value()) <= 2048 - entry.length()) entry += text->Value();
                else if (text) {
                    entry.clear();
                    break;
                }
            }
            if (!queuePlaylistEntry(audio, xspfBase(*location, trackBase), entry, count)) {
                return PlaylistResult::Memory;
            }
        }
    }
    return count ? PlaylistResult::Ready : PlaylistResult::Empty;
}

bool failRadioPlaylist(const char* message) {
    radioPlaylistFailure = message;
    recordM3uPlaylistPhase(message);
    return false;
}

bool downloadRadioPlaylist(Audio& audio, const char* stationUrl) {
    struct DownloadScope {
        DownloadScope() { downloadingPlaylist.store(activeRadio, std::memory_order_release); }
        ~DownloadScope() { downloadingPlaylist.store(0, std::memory_order_release); }
    } scope;
    String url = stationUrl;
    recordM3uPlaylistPhase("Downloading playlist", stationUrl);

    std::unique_ptr<char, decltype(&free)> data(static_cast<char*>(ps_malloc(maxPlaylistBytes + 1)), &free);
    if (!data) {
        return failRadioPlaylist("Playlist download ran out of PSRAM");
    }
    PlaylistDownloadBuffer body(data.get());
    const bool downloaded = downloadPlaylist(url, body);
    if (audio.cancelRadioRead.load(std::memory_order_relaxed)) return false;
    if (!downloaded) {
        if (playlistUrlPath(stationUrl).endsWith(".m3u8")) {
            data.reset();
            recordM3uPlaylistPhase("Using native HLS decoder");
            return audio.connectHlsPlaylist(stationUrl);
        }
        return failRadioPlaylist("Playlist download failed");
    }

    const char* start = data.get();
    const char* end = start + body.size;
    if (body.size >= 3 && memcmp(start, "\xef\xbb\xbf", 3) == 0) start += 3;
    for (const char* p = start; p < end; ++p) {
        const auto byte = static_cast<unsigned char>(*p);
        if (byte < ' ' && byte != '\r' && byte != '\n' && byte != '\t') {
            return failRadioPlaylist("Response is not a text playlist");
        }
    }

    const char* first = start + strspn(start, " \r\n\t");
    const bool xml = *first == '<' || playlistUrlPath(url).endsWith(".xspf");
    const auto parsed = xml ? queueXspf(audio, url, first, end - first)
                            : queueM3u(audio, url, start, end);
    if (parsed != PlaylistResult::Ready) {
        audio.clearM3uTrial();
        if (parsed == PlaylistResult::Hls) {
            data.reset();
            recordM3uPlaylistPhase("HLS playlist handed to decoder");
            return audio.connectHlsPlaylist(url.c_str());
        }
        return failRadioPlaylist(parsed == PlaylistResult::Memory ? "Playlist exceeds memory budget" :
                                 parsed == PlaylistResult::Empty ? "No HTTP or HTTPS streams found" :
                                 "Invalid playlist document");
    }
    recordM3uPlaylistPhase("Playlist downloaded", url.c_str());
    data.reset();
    return !audio.cancelRadioRead.load(std::memory_order_relaxed) && audio.startM3uUrls();
}

}

static bool connectRadioStation(Audio& audio, const char* stationUrl) {
    radioPlaylistFailure = nullptr;
    audio.clearM3uTrial();
    const String path = playlistUrlPath(stationUrl);
    audio.m3uDownloadAttempted = path.endsWith(".m3u") || path.endsWith("/m3u") ||
                                 path.endsWith(".m3u8") || path.endsWith(".xspf");
    if (audio.m3uDownloadAttempted) return downloadRadioPlaylist(audio, stationUrl);
    return audio.connecttohost(stationUrl);
}
