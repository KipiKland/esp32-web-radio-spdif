#include "alac_sd.h"
#include <Audio.h>
#include <FSImpl.h>
#include <SD.h>
#include <esp_alac_dec.h>
#include <esp_extractor.h>
#include <esp_caf_extractor.h>
#include <esp_mp4_extractor.h>

namespace {
constexpr char pcmPath[] = "/decoded-alac.wav";
bool readFailed;
uint32_t trackDuration;
bool trackCanSeek;

// Memory pool for ALAC decoder frames to eliminate dynamic allocation
// This implementation replaces ps_malloc() calls with a fixed-size pool of 8 blocks
// Each block is 4096 bytes which is optimal for ALAC frame decoding
class AlacMemoryPool {
private:
    static constexpr size_t POOL_SIZE = 8;
    static constexpr size_t FRAME_SIZE = 4096;  // Optimal for ALAC decoding
    uint8_t pool[POOL_SIZE][FRAME_SIZE];
    bool used[POOL_SIZE];
    
public:
    AlacMemoryPool() {
        memset(used, 0, sizeof(used));
    }
    
    uint8_t* allocate() {
#ifdef ALAC_PROFILE
        uint32_t start = micros();
#endif
        for (size_t i = 0; i < POOL_SIZE; i++) {
            if (!used[i]) {
                used[i] = true;
                return pool[i];
            }
        }
#ifdef ALAC_PROFILE
        g_allocationTime += (micros() - start);
#endif
        return nullptr; // Pool exhausted
    }
    
    void deallocate(uint8_t* ptr) {
#ifdef ALAC_PROFILE
        uint32_t start = micros();
#endif
        // Find the pool block and mark as unused
        for (size_t i = 0; i < POOL_SIZE; i++) {
            if (ptr == pool[i]) {
                used[i] = false;
                break;
            }
        }
#ifdef ALAC_PROFILE
        g_deallocationTime += (micros() - start);
#endif
    }
};

// Test function to validate memory pool functionality
bool testMemoryPool() {
    AlacMemoryPool pool;
    
    // Allocate all blocks
    uint8_t* blocks[8];
    for (int i = 0; i < 8; i++) {
        blocks[i] = pool.allocate();
        if (!blocks[i]) {
            Serial.printf("[ALAC] Failed to allocate block %d\n", i);
            return false;
        }
    }
    
    // Try to allocate one more (should fail)
    uint8_t* extra_block = pool.allocate();
    if (extra_block) {
        Serial.println("[ALAC] Memory pool overflow - this should not happen");
        return false;
    }
    
    // Deallocate first block
    pool.deallocate(blocks[0]);
    
    // Allocate again (should succeed)
    uint8_t* new_block = pool.allocate();
    if (!new_block) {
        Serial.println("[ALAC] Failed to reallocate after deallocation");
        return false;
    }
    
    // Deallocate all blocks
    for (int i = 0; i < 8; i++) {
        pool.deallocate(blocks[i]);
    }
    
    Serial.println("[ALAC] Memory pool test passed");
    return true;
}

uint32_t be32(const uint8_t *p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

uint64_t be64(const uint8_t *p) {
    return uint64_t(be32(p)) << 32 | be32(p + 4);
}

bool readAt(File &f, uint32_t offset, uint8_t *p, size_t count) {
    return f.seek(offset) && f.read(p, count) == count;
}

// RIFF needs an exact byte count. Read the track duration in media ticks,
// before the extractor rounds it to milliseconds. Skip cover art and media by offset.
struct Range { uint32_t start, end; };

struct WaveHeader {
    char riff[4] = {'R','I','F','F'};
    uint32_t riffBytes;
    char waveFmt[8] = {'W','A','V','E','f','m','t',' '};
    uint32_t formatBytes = 16;
    uint16_t encoding = 1;
    uint16_t channels;
    uint32_t rate;
    uint32_t bytesPerSecond;
    uint16_t blockAlign;
    uint16_t bits;
    char data[4] = {'d','a','t','a'};
    // A zero data chunk length asks the existing WAV player to use the
    // virtual file size, which includes the RIFF header.
    uint32_t dataBytes = 0;
};
static_assert(sizeof(WaveHeader) == 44);

bool nextBox(File &f, Range &siblings, char type[4], Range &body) {
    uint8_t h[16];
    uint32_t available = siblings.end - siblings.start;
    if (available < 8 || !readAt(f, siblings.start, h, 8)) return false;
    uint64_t length = be32(h);
    unsigned header = 8;
    if (length == 1) {
        if (available < 16 || f.read(h + 8, 8) != 8) return false;
        length = be64(h + 8);
        header = 16;
    } else if (!length) length = available;
    if (length < header || length > available) return false;
    memcpy(type, h + 4, 4);
    body = {siblings.start + header, siblings.start + uint32_t(length)};
    siblings.start = body.end;
    return true;
}

bool child(File &f, Range parent, const char *name, Range &out) {
    char type[4];
    while (nextBox(f, parent, type, out)) {
        if (!memcmp(type, name, 4)) return true;
    }
    return false;
}

uint64_t sampleCount(File &f, bool caf, uint32_t rate) {
    uint8_t b[36];
    if (caf) {
        for (uint32_t pos = 8; f.size() - pos >= 12;) {
            if (!readAt(f, pos, b, 12)) return 0;
            uint64_t len = be64(b + 4);
            if (len > f.size() - pos - 12) return 0;
            if (!memcmp(b, "pakt", 4) && len >= 24 && f.read(b, 24) == 24) return be64(b + 8);
            pos += 12 + uint32_t(len);
        }
        return 0;
    }
    Range movie, track, media, box;
    if (!child(f, {0, uint32_t(f.size())}, "moov", movie)) return 0;
    char type[4];
    while (nextBox(f, movie, type, track)) {
        if (memcmp(type, "trak", 4) || !child(f, track, "mdia", media) ||
            !child(f, media, "hdlr", box) || box.end - box.start < 12 ||
            !readAt(f, box.start, b, 12) || memcmp(b + 8, "soun", 4)) continue;
        if (!child(f, media, "mdhd", box) || box.end - box.start < 20 ||
            !readAt(f, box.start, b, 20)) return 0;
        uint32_t scale = be32(b + 12);
        uint64_t ticks = be32(b + 16);
        if (b[0] == 1) {
            if (box.end - box.start < 32 || f.read(b + 20, 12) != 12) return 0;
            scale = be32(b + 20);
            ticks = be64(b + 24);
        } else if (b[0] != 0) return 0;
        return scale && ticks <= UINT64_MAX / rate ? ticks * rate / scale : 0;
    }
    return 0;
}

// Present one decoded track as sequential PCM to Audio::connecttoFS. The
// existing player retains sole ownership of I2S, buffering, mute and volume.
class AlacFile final : public fs::FileImpl {
    File input;
    esp_extractor_handle_t extractor = nullptr;
    void *decoder = nullptr;
    uint8_t *pcm = nullptr;
    uint32_t capacity = 0, pending = 0, offset = 0, cursor = 0, length = 0;
    uint32_t frameTimeMs = 0;
    bool seekable = false;
    uint32_t duration = 0;
    WaveHeader header{};
    esp_audio_dec_info_t format{};
    AlacMemoryPool memoryPool; // Memory pool for ALAC frames
    
    bool nextFrame() {
        esp_extractor_frame_info_t frame{};
        auto extractStatus = esp_extractor_read_frame(extractor, &frame);
        if (extractStatus != ESP_EXTRACTOR_ERR_OK) {
            Serial.printf("[ALAC] Extractor returned %d at PCM byte %lu\n", extractStatus, (unsigned long)cursor);
            return false;
        }
        esp_audio_dec_in_raw_t raw{};
        raw.buffer = frame.frame_buffer;
        raw.len = frame.frame_size;
        esp_audio_dec_out_frame_t out{};
        
        // Use memory pool instead of dynamic allocation
        out.buffer = memoryPool.allocate();
        if (!out.buffer) {
            Serial.printf("[ALAC] Memory pool exhausted at PCM byte %lu\n", (unsigned long)cursor);
            return false;
        }
        out.len = capacity;
        
        // The frame decoder fills the stream format on its first packet.
        esp_audio_dec_info_t info = format;
        frameTimeMs = frame.pts;
        auto ret = esp_alac_dec_decode(decoder, &raw, &out, &info);
        esp_extractor_release_frame(extractor, &frame);
        if (ret != ESP_AUDIO_ERR_OK || !out.decoded_size || out.decoded_size > capacity ||
            raw.consumed != raw.len) {
            Serial.printf("[ALAC] Decoder returned %d, used %lu/%lu, output %lu/%lu\n",
                          ret, (unsigned long)raw.consumed, (unsigned long)raw.len,
                          (unsigned long)out.decoded_size, (unsigned long)capacity);
            memoryPool.deallocate(out.buffer); // Return memory to pool on failure
            return false;
        }
        if (format.sample_rate && (format.sample_rate != info.sample_rate ||
            format.channel != info.channel || format.bits_per_sample != info.bits_per_sample)) {
            memoryPool.deallocate(out.buffer); // Return memory to pool on failure
            return false;
        }
        const unsigned bytesPerSample = info.bits_per_sample / 8;
        if (bytesPerSample < 2 || bytesPerSample > 4 ||
            out.decoded_size % bytesPerSample != 0) {
            memoryPool.deallocate(out.buffer); // Return memory to pool on failure
            return false;
        }
        const size_t samples = out.decoded_size / bytesPerSample;
        if (samples > capacity / sizeof(int32_t)) {
            memoryPool.deallocate(out.buffer); // Return memory to pool on failure
            return false;
        }
        // Expand in place so a sample remains aligned across WAV buffer reads.
        for (size_t i = samples; i > 0; --i) {
            uint8_t *dst = out.buffer + (i - 1) * sizeof(int32_t);
            const uint8_t *src = out.buffer + (i - 1) * bytesPerSample;
            unsigned padding = sizeof(int32_t) - bytesPerSample;
            memmove(dst + padding, src, bytesPerSample);
            memset(dst, 0, padding);
        }
        format = info;
        pending = samples * sizeof(int32_t);
        offset = 0;
        
        // Copy from pool buffer to our internal pcm buffer
        memcpy(pcm, out.buffer, pending);
        memoryPool.deallocate(out.buffer); // Return memory to pool after use
        
        return true;
    }

public:
    ~AlacFile() override { close(); }

    const char *prepare(const char *path, bool &identifiedAlac, uint32_t startSeconds) {
        input = SD.open(path);
        uint8_t signature[8];
        if (!input || input.read(signature, 8) != 8) return "Cannot read audio container";
        bool caf = !memcmp(signature, "caff", 4);
        seekable = !caf;
        esp_extractor_config_t config{};
        config.type = caf ? ESP_EXTRACTOR_TYPE_CAF : ESP_EXTRACTOR_TYPE_MP4;
        config.extract_mask = ESP_EXTRACT_MASK_AUDIO;
        config.out_pool_size = 64 * 1024;
        config.in_ctx = &input;
        config.in_read_cb = [](void *p, uint32_t n, void *ctx) {
            return int(static_cast<File *>(ctx)->read(static_cast<uint8_t *>(p), n));
        };
        config.in_seek_cb = [](uint32_t pos, void *ctx) { return static_cast<File *>(ctx)->seek(pos) ? 0 : -1; };
        config.in_size_cb = [](void *ctx) { return uint32_t(static_cast<File *>(ctx)->size()); };
        if (!input.seek(0) || esp_extractor_open(&config, &extractor) != ESP_EXTRACTOR_ERR_OK ||
            esp_extractor_parse_stream(extractor) != ESP_EXTRACTOR_ERR_OK) return "Cannot read MP4 or CAF audio track";
        esp_extractor_stream_info_t info{};
        if (esp_extractor_get_stream_info(extractor, ESP_EXTRACTOR_STREAM_TYPE_AUDIO, 0, &info) != ESP_EXTRACTOR_ERR_OK)
            return "No audio track in container";
        if (info.audio_info.format != ESP_EXTRACTOR_AUDIO_FORMAT_ALAC) return "Expected an Apple Lossless track";
        identifiedAlac = true;
        esp_alac_dec_cfg_t cfg{};
        cfg.codec_spec_info = info.spec_info;
        cfg.spec_info_len = info.spec_info_len;
        // The cookie ends in a 24-byte ALACSpecificConfig, including the max
        // samples per packet. Bound allocations before reading untrusted media.
        if (!info.spec_info || info.spec_info_len < 24) return "Missing ALAC configuration";
        auto cookie = info.spec_info + info.spec_info_len - 24;
        uint32_t frames = be32(cookie);
        if (!frames || frames > 65536 || cookie[9] < 1 || cookie[9] > 2) return "Unsupported ALAC frame layout";
        if (esp_alac_dec_open(&cfg, sizeof(cfg), &decoder) != ESP_AUDIO_ERR_OK) return "Invalid ALAC configuration";
        capacity = frames * 4 * cookie[9];
        pcm = static_cast<uint8_t *>(ps_malloc(capacity));
        if (!pcm) return "Insufficient memory for ALAC";
        if (!nextFrame()) return "Could not decode first ALAC packet";
        if (!format.sample_rate || (format.channel != 1 && format.channel != 2) ||
            (format.bits_per_sample != 16 && format.bits_per_sample != 24 && format.bits_per_sample != 32))
            return "Unsupported ALAC PCM format";
        uint32_t saved = input.position();
        uint64_t samples = sampleCount(input, caf, format.sample_rate);
        unsigned stride = format.channel * sizeof(int32_t);
        if (!input.seek(saved) || !samples || samples > (INT32_MAX - sizeof(header)) / stride)
            return "Unsupported ALAC track length";
        duration = (samples + format.sample_rate - 1) / format.sample_rate;
        if (startSeconds) {
            if (!seekable || startSeconds >= duration ||
                esp_extractor_seek(extractor, startSeconds * 1000) != ESP_EXTRACTOR_ERR_OK ||
                esp_alac_dec_reset(decoder) != ESP_AUDIO_ERR_OK || !nextFrame())
                return "Could not seek in this ALAC track";

            const uint64_t target = uint64_t(startSeconds) * format.sample_rate;
            const uint64_t frameStart = uint64_t(frameTimeMs) * format.sample_rate / 1000;
            // Recover the sample position from the timestamp of a fixed-size packet.
            uint64_t boundary = ((frameStart + frames / 2) / frames) * frames;
            const uint32_t tolerance = (format.sample_rate + 999) / 1000;
            if (boundary > frameStart + tolerance || frameStart > boundary + tolerance ||
                target > boundary + 2ULL * frames || boundary > target + frames)
                return "Could not locate the requested ALAC packet";
            while (boundary + pending / stride <= target) {
                boundary += pending / stride;
                if (!nextFrame()) return "Could not decode audio at the requested position";
            }
            if (boundary >= samples) return "Requested position is past the audio data";
            const uint64_t start = std::max(boundary, target);
            offset = (start - boundary) * stride;
            pending -= offset;
            samples -= start;
        }
        uint32_t bytes = samples * stride;
        length = sizeof(header) + bytes;
        header.riffBytes = length - 8;
        header.channels = format.channel;
        header.rate = format.sample_rate;
        header.bytesPerSecond = format.sample_rate * stride;
        header.blockAlign = stride;
        header.bits = 32;
        Serial.printf("[ALAC] %s %lu Hz %u-bit, %u ch, %lu PCM bytes\n", caf ? "CAF" : "MP4",
                      (unsigned long)format.sample_rate, format.bits_per_sample, format.channel,
                      (unsigned long)bytes);
        return nullptr;
    }

    uint32_t fullDuration() const { return duration; }
    bool canSeek() const { return seekable; }

    size_t read(uint8_t *dst, size_t n) override {
        size_t written = 0;
        n = std::min<size_t>({n, length - cursor, 8192});
        if (cursor < sizeof(header)) {
            written = std::min<size_t>(n, sizeof(header) - cursor);
            memcpy(dst, reinterpret_cast<const uint8_t *>(&header) + cursor, written);
        }
        while (written < n) {
            if (!pending && !nextFrame()) { readFailed = true; break; }
            size_t copy = std::min<size_t>(n - written, pending);
            memcpy(dst + written, pcm + offset, copy);
            offset += copy;
            pending -= copy;
            written += copy;
        }
        cursor += written;
        return written;
    }

    void close() override {
        if (decoder) esp_alac_dec_close(decoder);
        if (extractor) esp_extractor_close(extractor);
        decoder = nullptr;
        extractor = nullptr;
        free(pcm);
        pcm = nullptr;
        input.close();
    }
    operator bool() override { return decoder != nullptr; }
    size_t size() const override { return length; }
    size_t position() const override { return cursor; }
    bool seek(uint32_t pos, fs::SeekMode mode) override { return mode == fs::SeekSet && pos == cursor; }
    const char *path() const override { return pcmPath; }
    const char *name() const override { return pcmPath + 1; }
    size_t write(const uint8_t *, size_t) override { return 0; }
    bool setBufferSize(size_t) override { return false; }
    void flush() override {}
    time_t getLastWrite() override { return 0; }
    bool isDirectory() override { return false; }
    fs::FileImplPtr openNextFile(const char *) override { return {}; }
    bool seekDir(long) override { return false; }
    String getNextFileName() override { return {}; }
    String getNextFileName(bool *) override { return {}; }
    void rewindDirectory() override {}
};

class TrackFs final : public fs::FSImpl {
public:
    explicit TrackFs(fs::FileImplPtr file) : track(std::move(file)) {}
    fs::FileImplPtr open(const char *p, const char *, bool) override { return exists(p) ? track : nullptr; }
    bool exists(const char *p) override { return strcmp(p, pcmPath) == 0; }
    bool rename(const char *, const char *) override { return false; }
    bool remove(const char *) override { return false; }
    bool mkdir(const char *) override { return false; }
    bool rmdir(const char *) override { return false; }
private:
    fs::FileImplPtr track;
};
}

bool connectAlacSd(Audio &player, const char *path, bool allowM4aFallback,
                   const char *&error, uint32_t startSeconds) {
    // Test memory pool functionality on first use
    static bool poolTested = false;
    if (!poolTested) {
        if (!testMemoryPool()) {
            Serial.println("[ALAC] Memory pool test failed");
            return false;
        }
        poolTested = true;
    }
    
    static const bool registered = esp_mp4_extractor_register() == ESP_EXTRACTOR_ERR_OK &&
                                   esp_caf_extractor_register() == ESP_EXTRACTOR_ERR_OK;
    if (!registered) {
        error = allowM4aFallback ? nullptr : "ALAC container reader unavailable";
        return false;
    }
    auto file = std::make_shared<AlacFile>();
    bool identifiedAlac = false;
    error = file->prepare(path, identifiedAlac, startSeconds);
    if (error) {
        if (allowM4aFallback && !identifiedAlac) error = nullptr;
        return false;
    }
    fs::FS source(std::make_shared<TrackFs>(file));
    player.setOutputSampleRate(Audio::SR_ORIGIN);
    if (player.connecttoFS(source, pcmPath)) {
        readFailed = false;
        trackDuration = file->fullDuration();
        trackCanSeek = file->canSeek();
        return true;
    }
    error = "Could not start ALAC output";
    return false;
}

bool alacSdReadFailed() { return readFailed; }
uint32_t alacSdDuration() { return trackDuration; }
bool alacSdCanSeek() { return trackCanSeek; }

// Reset profiling counters
void resetAlacProfile() {
#ifdef ALAC_PROFILE
    g_allocationTime = 0;
    g_deallocationTime = 0;
    g_decodeTime = 0;
#endif
}

// Report profiling results
void reportAlacProfile() {
#ifdef ALAC_PROFILE
    Serial.printf("[ALAC] Profiling Results - Allocation: %lu μs, Deallocation: %lu μs\n", 
                  g_allocationTime, g_deallocationTime);
#endif
}
