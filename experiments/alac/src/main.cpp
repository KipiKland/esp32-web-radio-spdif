#include <Arduino.h>
#include <ESP_I2S.h>
#include <SD.h>
#include <SPI.h>
#include <esp_alac_dec.h>
#include <esp_audio_simple_dec.h>
#include <esp_audio_simple_dec_reg.h>
#include <esp_log.h>
#include <esp_rom_crc.h>
#include <impl/esp_m4a_dec.h>
#include <impl/esp_m4a_parse.h>

namespace {
extern const uint8_t tone96[] asm("_binary_fixtures_96000_m4a_start");
extern const uint8_t end96[] asm("_binary_fixtures_96000_m4a_end");
extern const uint8_t tone44[] asm("_binary_fixtures_44100_m4a_start");
extern const uint8_t end44[] asm("_binary_fixtures_44100_m4a_end");

I2SClass output(I2S_NUM_1);
uint32_t outputRate;
uint8_t volume = 100;
bool muted, stopped, ready, sdReady;
uint8_t encoded[4096];
// ALAC commonly produces 4096 samples per channel per frame.
uint8_t pcm[4096 * 2 * sizeof(int32_t)];
int32_t slots[256 * 2];

struct Result {
    uint32_t rate = 0;
    uint8_t bits = 0;
    uint64_t frames = 0;
    uint32_t crc = 0;
};

esp_es_parse_err_t parseAlac(esp_es_parse_raw_t *raw, esp_es_parse_frame_info_t *frame) {
    auto status = esp_m4a_parse_frame(raw, frame);
    // High-rate M4A tracks can have zero in the sample entry's 16.16 rate.
    // The ALACSpecificConfig stores the full 32-bit rate at offset 20.
    auto *extra = static_cast<esp_m4a_parse_extra_info_t *>(frame->extra_data);
    if (frame->aud_info.sample_rate || !extra || extra->dec_type != ESP_AUDIO_TYPE_ALAC ||
        !extra->spec_info) return status;
    const uint8_t *config = extra->spec_info;
    if (extra->spec_info_len == 36 && memcmp(config + 4, "alac", 4) == 0) config += 12;
    else if (extra->spec_info_len != 24) return status;
    uint32_t rate = (uint32_t(config[20]) << 24) | (uint32_t(config[21]) << 16) |
                    (uint32_t(config[22]) << 8) | config[23];
    if (rate >= 1000 && rate <= 384000) frame->aud_info.sample_rate = rate;
    return status;
}

void controls(char key) {
    switch (key) {
        case '+': volume = min(100, volume + 10); break;
        case '-': volume = max(0, volume - 10); break;
        case 'm': muted = !muted; break;
        case 'q': stopped = true; return;
        default: return;
    }
    Serial.printf("Volume %u%%, mute %s\n", volume, muted ? "on" : "off");
}

bool setRate(uint32_t rate) {
    if (rate == outputRate && rate != 0) return true;
    if (rate != 44100 && rate != 48000 && rate != 88200 && rate != 96000) {
        Serial.printf("Unsupported output rate %lu Hz\n", (unsigned long)rate);
        return false;
    }
    bool ok = outputRate
        ? output.configureTX(rate, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO)
        : output.begin(I2S_MODE_STD, rate, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    if (!ok) {
        Serial.printf("I2S configuration failed (%d)\n", output.lastError());
        output.end();
        outputRate = 0;
        return false;
    }
    outputRate = rate;
    return true;
}

// Packed little-endian PCM to left-aligned I2S. Keep the upper 24 bits for S/PDIF.
int32_t slotSample(const uint8_t *p, unsigned bytes) {
    uint32_t word = 0;
    for (unsigned i = 0; i < bytes; ++i) word |= uint32_t(p[i]) << (8 * i);
    return static_cast<int32_t>((word << (8 * (4 - bytes))) & 0xffffff00u);
}

bool writePcm(const esp_audio_simple_dec_info_t &info, size_t size, Result &result) {
    const unsigned bytes = info.bits_per_sample / 8;
    if ((info.channel != 1 && info.channel != 2) ||
        (info.bits_per_sample != 16 && info.bits_per_sample != 24 && info.bits_per_sample != 32) ||
        size % (info.channel * bytes) != 0) {
        Serial.println("Unsupported PCM layout");
        return false;
    }
    if (!setRate(info.sample_rate)) return false;
    if (!result.frames) {
        Serial.printf("PCM %lu Hz, %u-bit, %u ch -> I2S %lu Hz\n",
                      (unsigned long)info.sample_rate, info.bits_per_sample, info.channel,
                      (unsigned long)output.txSampleRate());
    }
    result.rate = info.sample_rate;
    result.bits = info.bits_per_sample;
    const uint8_t *p = pcm;
    size_t remaining = size / (bytes * info.channel);
    while (remaining) {
        while (Serial.available()) controls(Serial.read());
        if (stopped) return false;
        size_t frames = min(remaining, sizeof(slots) / (2 * sizeof(slots[0])));
        for (size_t i = 0; i < frames; ++i) {
            slots[2*i] = slotSample(p, bytes);
            slots[2*i+1] = info.channel == 1 ? slots[2*i] : slotSample(p + bytes, bytes);
            p += bytes * info.channel;
        }
        const size_t count = frames * 2 * sizeof(slots[0]);
        if (muted || volume < 100) {
            for (size_t i = 0; i < frames * 2; ++i) {
                slots[i] = muted ? 0 : (int64_t(slots[i]) * volume / 100) & ~int64_t(255);
            }
        }
        if (output.write(slots, count) != count) {
            Serial.printf("I2S write failed (%d)\n", output.lastError());
            return false;
        }
        result.crc = esp_rom_crc32_le(result.crc, reinterpret_cast<uint8_t *>(slots), count);
        result.frames += frames;
        remaining -= frames;
    }
    return true;
}

template<typename Read>
bool decode(size_t remaining, Read read, Result &result) {
    esp_audio_simple_dec_cfg_t config{};
    config.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_M4A;
    esp_audio_simple_dec_handle_t decoder = nullptr;
    if (esp_audio_simple_dec_open(&config, &decoder) != ESP_AUDIO_ERR_OK) {
        Serial.println("M4A decoder open failed");
        return false;
    }
    stopped = false;
    bool ok = true;
    while (ok && remaining) {
        size_t request = min(remaining, sizeof(encoded));
        size_t length = read(encoded, request);
        if (!length || length > request) {
            Serial.println("Encoded stream read failed");
            ok = false;
            break;
        }
        remaining -= length;
        esp_audio_simple_dec_raw_t raw{};
        raw.buffer = encoded;
        raw.len = length;
        raw.eos = remaining == 0;
        while (ok && raw.len) {
            esp_audio_simple_dec_out_t frame{};
            frame.buffer = pcm;
            frame.len = sizeof(pcm);
            raw.consumed = 0;
            auto status = esp_audio_simple_dec_process(decoder, &raw, &frame);
            if (status != ESP_AUDIO_ERR_OK || raw.consumed > raw.len ||
                frame.decoded_size > sizeof(pcm) || (!raw.consumed && !frame.decoded_size)) {
                Serial.printf("Decoder stopped (status %d, needed %lu bytes)\n",
                              status, (unsigned long)frame.needed_size);
                ok = false;
                break;
            }
            if (frame.decoded_size) {
                esp_audio_simple_dec_info_t info{};
                ok = esp_audio_simple_dec_get_info(decoder, &info) == ESP_AUDIO_ERR_OK &&
                     writePcm(info, frame.decoded_size, result);
            }
            raw.buffer += raw.consumed;
            raw.len -= raw.consumed;
        }
    }
    esp_audio_simple_dec_close(decoder);
    // Let the six 240-frame DMA buffers drain before a subsequent clock change.
    if (outputRate) delay(1 + 1440000 / outputRate);
    Serial.printf("%s frames=%llu crc32=%08lx\n", stopped ? "Stopped" : "Decoded",
                  (unsigned long long)result.frames, (unsigned long)result.crc);
    return ok && result.frames > 0;
}

bool mountSd() {
    if (!sdReady) sdReady = SD.begin(43, SPI, 4000000);
    if (!sdReady) Serial.println("SD mount failed");
    return sdReady;
}

bool playFile(const String &path, Result &result) {
    if (!mountSd()) return false;
    File file = SD.open(path);
    if (!file || file.isDirectory()) {
        Serial.println("File open failed");
        return false;
    }
    return decode(file.size(), [&](uint8_t *buf, size_t len) { return file.read(buf, len); }, result);
}

bool sdReference(const uint8_t *data, size_t size, Result &result) {
    if (!mountSd()) return false;
    // This standalone firmware is the card's sole writer. Preserve any existing file.
    const char *path = "/alac-prototype-test.tmp";
    if (SD.exists(path)) {
        Serial.println("SD test path already exists");
        return false;
    }
    File fixture = SD.open(path, FILE_WRITE);
    if (!fixture) return false;
    bool written = fixture.write(data, size) == size;
    fixture.close();
    bool played = written && playFile(path, result);
    if (!SD.remove(path)) {
        Serial.println("Could not remove SD test fixture");
        return false;
    }
    return played;
}

void reference(const uint8_t *data, size_t size, uint32_t rate, uint8_t bits, uint32_t crc, bool fromSd) {
    Result result;
    auto read = [&](uint8_t *buffer, size_t count) {
        memcpy(buffer, data, count);
        data += count;
        return count;
    };
    bool ok = fromSd ? sdReference(data, size, result) : decode(size, read, result);
    bool match = ok && result.rate == rate && result.bits == bits &&
                 result.frames == rate / 2 && result.crc == crc;
    Serial.printf("%s reference %lu Hz %s\n", fromSd ? "SD" : "Flash",
                  (unsigned long)rate, match ? "PASS" : "FAIL");
}

void command(const String &cmd) {
    if (cmd == "96" || cmd == "sd96")
        reference(tone96, end96 - tone96, 96000, 24, 0x3b6b02d9, cmd == "sd96");
    else if (cmd == "44" || cmd == "sd44")
        reference(tone44, end44 - tone44, 44100, 16, 0xc89ea978, cmd == "sd44");
    else if (cmd.startsWith("/")) {
        Result result;
        playFile(cmd, result);
    } else if (cmd.length() == 1) controls(cmd[0]);
    else Serial.printf("ALAC ready, SD %s. Send 96, 44, sd96, sd44, or /path/file.m4a. Controls: + - m q\n",
                       sdReady ? "mounted" : "unavailable");
}
} // namespace

void setup() {
    Serial.begin(115200);
    esp_log_set_vprintf([](const char *format, va_list args) {
        char message[384];
        int length = vsnprintf(message, sizeof(message), format, args);
        Serial.print(message);
        return length;
    });
    esp_log_level_set("*", ESP_LOG_WARN);
    output.setPins(10, 2, 11, -1, 1);
    pinMode(43, OUTPUT);
    digitalWrite(43, HIGH);
    SPI.begin(44, 13, 12, 43);
    mountSd();
    esp_audio_simple_dec_reg_info_t m4a{};
    m4a.decoder_ops = ESP_M4A_DEC_DEFAULT_OPS();
    m4a.parser = parseAlac;
    m4a.free = esp_m4a_parse_free_extra_data;
    ready = esp_alac_dec_register() == ESP_AUDIO_ERR_OK &&
            esp_audio_simple_dec_register(ESP_AUDIO_SIMPLE_DEC_TYPE_M4A, &m4a) == ESP_AUDIO_ERR_OK;
    if (ready) command("");
}

void loop() {
    if (Serial.available()) {
        String line = Serial.readStringUntil('\n');
        line.trim();
        if (ready) command(line);
        else Serial.println("Codec registration failed");
    }
    delay(1);
}
