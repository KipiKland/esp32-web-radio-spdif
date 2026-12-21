#include "sd_media.h"
#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <atomic>

namespace SdMedia {
namespace {
#ifdef H705_USB
// The RM67162 uses SPI2. Keep probes, filesystem reads and CID checks on SPI3.
SPIClass cardBus(HSPI);
#else
SPIClass& cardBus = SPI;
#endif
int chipSelect;
TaskHandle_t worker;
Job request;
Info response;
std::atomic<bool> completed{false};

// SD in SPI mode. Keep status checks bounded even with an empty socket.
// CMD0 is only legal here while the filesystem is unmounted.
uint8_t commandCrc(uint8_t command) {
    uint8_t crc = 0;
    for (unsigned i = 0; i < 5; ++i) {
        uint8_t data = i ? 0 : (0x40 | command);
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc <<= 1;
            if ((data ^ crc) & 0x80) crc ^= 0x09;
            data <<= 1;
        }
    }
    return (crc << 1) | 1;
}

struct Transaction {
    explicit Transaction(bool reset) {
        cardBus.beginTransaction(SPISettings(reset ? 400000 : 4000000, MSBFIRST, SPI_MODE0));
        digitalWrite(chipSelect, HIGH);
        for (int i = 0; i < (reset ? 10 : 1); ++i) cardBus.transfer(0xff);
        digitalWrite(chipSelect, LOW);
    }
    ~Transaction() {
        digitalWrite(chipSelect, HIGH);
        cardBus.transfer(0xff);
        cardBus.endTransaction();
    }
    uint8_t send(uint8_t cmd) {
        // Give a recently written card a chance to release the busy line.
        const uint32_t start = micros();
        while (cmd && cardBus.transfer(0xff) != 0xff) {
            if (micros() - start > 5000) return 0xff;
        }
        cardBus.transfer(0x40 | cmd);
        for (int i = 0; i < 4; ++i) cardBus.transfer(0);
        cardBus.transfer(commandCrc(cmd));
        for (int i = 0; i < 10; ++i) {
            const uint8_t r = cardBus.transfer(0xff);
            if (!(r & 0x80)) return r;
        }
        return 0xff;
    }
};

bool present() {
    const int pin = detectPin();
    if (pin >= 0) return pin == 1;
    // Match the driver startup sequence for cards that ignore the first CMD0.
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt) delay(10);
        Transaction bus(true);
        if (bus.send(0) == 1) return true;
    }
    return false;
}

// Validate the CID data block before deriving a stable, non-raw queue key.
// Zero means the reader must use mount-local identity only.
uint64_t readIdentity() {
    Transaction bus(false);
    if (bus.send(10) != 0) return 0;
    const uint32_t start = micros();
    uint8_t token;
    do {
        token = cardBus.transfer(0xff);
        if (micros() - start > 10000) return 0;
    } while (token == 0xff);
    if (token != 0xfe) return 0;
    uint64_t hash = 14695981039346656037ULL;
    uint16_t crc = 0;
    for (int i = 0; i < 16; ++i) {
        const uint8_t byte = cardBus.transfer(0xff);
        hash = (hash ^ byte) * 1099511628211ULL;
        crc ^= uint16_t(byte) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    const uint8_t high = cardBus.transfer(0xff);
    const uint8_t low = cardBus.transfer(0xff);
    return crc == ((high << 8) | low) ? hash : 0;
}

Info execute(Job job) {
    Info info;
    if (job == Job::Unmount) {
        SD.end();
        info.result = Result::Unmounted;
    } else if (job == Job::Probe) {
        info.result = present() ? Result::Present : Result::Absent;
    } else {
        for (const uint32_t hz : {20000000u, 10000000u, 4000000u}) {
            ++info.attempts;
            if (!SD.begin(chipSelect, cardBus, hz, "/sd", 10)) continue;
            info.hz = hz;
            info.capacity = SD.cardSize();
            info.identity = readIdentity();
            info.total = SD.totalBytes();
            info.used = SD.usedBytes();
            if (info.total && info.used <= info.total && matches(info.identity)) {
                info.result = Result::Mounted;
                return info;
            }
            SD.end();
        }
        info.result = Result::Failed;
    }
    return info;
}

void run(void*) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        response = execute(request);
        completed.store(true, std::memory_order_release);
    }
}
}

int detectPin() {
#ifdef SD_DETECT_PIN
    return digitalRead(SD_DETECT_PIN) == LOW ? 1 : 0;
#else
    return -1;
#endif
}

bool matches(uint64_t identity) {
    if (detectPin() == 0) return false;
    if (identity) return readIdentity() == identity;
    Transaction bus(false);
    // CMD13 returns a two-byte status. A missing card cannot return R1=0.
    if (bus.send(13) != 0) return false;
    cardBus.transfer(0xff);
    return true;
}

bool begin(int cs, int clk, int miso, int mosi) {
    chipSelect = cs;
    pinMode(cs, OUTPUT);
    digitalWrite(cs, HIGH);
#ifdef SD_DETECT_PIN
    pinMode(SD_DETECT_PIN, INPUT_PULLUP);
#endif
    if (!cardBus.begin(clk, miso, mosi, cs)) return false;
    return xTaskCreatePinnedToCore(run, "sdMedia", 6144, nullptr, 1, &worker, 0) == pdPASS;
}

uint32_t workerStackFree() {
    return worker ? uxTaskGetStackHighWaterMark(worker) : 0;
}

void submit(Job job) {
    request = job;
    xTaskNotifyGive(worker);
}

bool poll(Info& result) {
    if (!completed.exchange(false, std::memory_order_acquire)) return false;
    result = response;
    return true;
}
}
