
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_system.h>
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <time.h>
#include <esp_sntp.h>
#include <lwip/sockets.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <cstdarg>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <strings.h>
#include <memory>
#include <new>
#include <vector>
#include <LittleFS.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Update.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include "radio_web_page.h"

// Affichage et tactile avant Audio.h
#include "radio_display.h"
#include "audio_badges.h"
#include "transport_icons.h"
#include <Audio.h>
#include "alac_sd.h"
#include "sd_media.h"
#include "audio_playback.h"
#include "radio_startup.h"
#include "serial_diagnostics.h"
#include <mbedtls/base64.h>

// ==========================================
// WIFI CONFIGURATION
// ==========================================
constexpr char DEFAULT_DEVICE_HOSTNAME[] = "esp32s3-webradio";
char deviceHostname[32] = "esp32s3-webradio";
constexpr char WIFI_SETUP_SSID[] = "ESP32-Radio-Setup";
constexpr char FIRMWARE_VERSION[] = "1.9.0";
constexpr char FIRMWARE_RELEASE_DATE[] = "2026-12-08";
constexpr char LATEST_RELEASE_API[] =
    "https://api.github.com/repos/KipiKland/esp32-web-radio-spdif/releases/latest";
constexpr char RELEASE_ASSET_PREFIX[] =
    "https://github.com/KipiKland/esp32-web-radio-spdif/releases/download/";
#ifdef H705_USB
constexpr char RELEASE_ASSET_NAME[] = "firmware-h705-usb.bin";
#else
constexpr char RELEASE_ASSET_NAME[] = "firmware.bin";
#endif
constexpr uint32_t FIRMWARE_UPDATE_INTERVAL_MS = 60UL * 60UL * 1000UL;

enum class FirmwareUpdateState : uint8_t {
    Idle,
    Checking,
    Available,
    UpToDate,
    Installing,
    CheckUnavailable,
    Failed
};

struct FirmwareUpdateSnapshot {
    FirmwareUpdateState state;
    char latestVersion[32];
    char message[96];
    char latestReleaseDate[11];
    uint8_t progress;
};

FirmwareUpdateSnapshot firmwareUpdate = {
    FirmwareUpdateState::Idle, "", "Waiting for Wi-Fi"
};
char firmwareAssetUrl[512] = "";
portMUX_TYPE firmwareUpdateMux = portMUX_INITIALIZER_UNLOCKED;
constexpr size_t UPDATE_STACK_BYTES = 12 * 1024;
std::atomic<uint32_t> lastUpdateStackFree{UINT32_MAX};
enum class UpdateOperation : uint32_t { Check = 1, Install };
uint32_t lastFirmwareUpdateCheck = 0;
bool firmwareInitialCheckPending = true;
char firmwareUpdateTouchMessage[64] = "";

// ==========================================
// NTP - EUROPE/ZURICH
// ==========================================
const char* TZ_INFO = "CET-1CEST,M3.5.0,M10.5.0/3";
struct TimeZoneOption {
    const char* label;
    const char* posixRule;
};

const TimeZoneOption TIME_ZONE_OPTIONS[] = {
    {"UTC-10:00 | Honolulu, Hawaii", "HST10"},
    {"UTC-09:00 / -08:00 | Anchorage, Alaska", "AKST9AKDT,M3.2.0,M11.1.0"},
    {"UTC-08:00 / -07:00 | Los Angeles, Vancouver (Pacific)", "PST8PDT,M3.2.0,M11.1.0"},
    {"UTC-07:00 / -06:00 | Denver, Edmonton (Mountain)", "MST7MDT,M3.2.0,M11.1.0"},
    {"UTC-07:00 | Phoenix, Arizona", "MST7"},
    {"UTC-06:00 / -05:00 | Chicago, Winnipeg (Central)", "CST6CDT,M3.2.0,M11.1.0"},
    {"UTC-05:00 / -04:00 | New York, Toronto (Eastern)", "EST5EDT,M3.2.0,M11.1.0"},
    {"UTC-03:00 | Sao Paulo, Brazil", "BRT3"},
    {"UTC+00:00 | Coordinated Universal Time (UTC)", "UTC0"},
    {"UTC+00:00 / +01:00 | London, United Kingdom", "GMT0BST,M3.5.0/1,M10.5.0/2"},
    {"UTC+01:00 / +02:00 | Central Europe (Zurich, Paris, Berlin) - default", TZ_INFO},
    {"UTC+02:00 / +03:00 | Eastern Europe (Athens, Helsinki)", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"UTC+02:00 | Johannesburg, South Africa", "SAST-2"},
    {"UTC+03:00 | Moscow, Russia", "MSK-3"},
    {"UTC+04:00 | Dubai, United Arab Emirates", "GST-4"},
    {"UTC+05:30 | India", "IST-5:30"},
    {"UTC+07:00 | Bangkok, Thailand", "ICT-7"},
    {"UTC+08:00 | Beijing, Singapore, Hong Kong", "CST-8"},
    {"UTC+08:00 | Perth, Australia", "AWST-8"},
    {"UTC+09:00 | Tokyo, Seoul", "JST-9"},
    {"UTC+09:30 / +10:30 | Adelaide, Australia", "ACST-9:30ACDT,M10.1.0,M4.1.0/3"},
    {"UTC+10:00 / +11:00 | Sydney, Australia", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"UTC+12:00 / +13:00 | Auckland, New Zealand", "NZST-12NZDT,M9.5.0,M4.1.0/3"}
};
constexpr size_t TIME_ZONE_OPTION_COUNT =
    sizeof(TIME_ZONE_OPTIONS) / sizeof(TIME_ZONE_OPTIONS[0]);
constexpr size_t NTP_SERVER_COUNT = 1;
constexpr size_t NTP_SERVER_MAX_LENGTH = 253;
using NtpServerName = char[NTP_SERVER_MAX_LENGTH + 1];
// lwIP retains hostname pointers. Stage web edits separately from the active list.
using NtpServerList = NtpServerName[NTP_SERVER_COUNT];
NtpServerList* ntpServerLists = nullptr;
NtpServerName* ntpServers = nullptr;
const NtpServerName* activeNtpServers = nullptr;
struct NtpSyncRecord {
    uint32_t count;
    time_t time;
    char server[NTP_SERVER_MAX_LENGTH + IPADDR_STRLEN_MAX + 4];
    char peerIp[IPADDR_STRLEN_MAX];
};
NtpSyncRecord lastNtpSync = {};
portMUX_TYPE ntpSyncMux = portMUX_INITIALIZER_UNLOCKED;
char configuredTimeZone[64] = "";

// Replace these URLs with preferred public radio streams.
constexpr uint8_t DEFAULT_STATION_VOLUME = 15;
constexpr uint8_t MAX_STATION_VOLUME = 21;

struct RadioStation {
    uint32_t id;
    char name[48];
    char url[radioUrlCapacity];
    uint8_t volume = DEFAULT_STATION_VOLUME;
    bool unstable = false; // Session history only, never persisted.
    const char* iconExtension = nullptr;
    uint32_t iconVersion = 0;
};

constexpr size_t MAX_RADIO_STATIONS = 64;
constexpr size_t MAX_RADIO_ICON_BYTES = 256 * 1024;
constexpr uint32_t STATION_VOLUME_SAVE_DELAY_MS = 750;
constexpr struct {
    uint32_t id;
    const char* name;
    const char* url;
} DEFAULT_RADIO_STATIONS[] = {
    {1, "Groove Salad [AAC128]", "https://ice1.somafm.com/groovesalad-128-aac"},
    {2, "Drone Zone [MP3128]", "https://ice1.somafm.com/dronezone-128-mp3"},
    {3, "FIP Electro [AAC192]", "https://icecast.radiofrance.fr/fipelectro-hifi.aac"},
    {4, "Lounge Radio [OGG128]", "https://player.streamhosting.ch/lounge128.ogg"},
    {5, "Space Station Soma [MP3128]", "https://ice1.somafm.com/spacestation-128-mp3"}
};

using StationList = std::unique_ptr<RadioStation[]>;
StationList radioStations;
size_t radioStationCount = 0;
uint32_t nextRadioStationId = 6;
uint32_t stationListVersion = 0;
bool radioIconCacheReady = false;
class RadioWebServer : public WebServer {
public:
    using WebServer::WebServer;
    uint32_t idleReleases = 0, maxHandlerMs = 0, maxGapMs = 0;

    void service() {
        const uint32_t start = millis();
        if (serviced) maxGapMs = std::max(maxGapMs, start - lastEnd);
        // A browser may open a speculative socket without sending any bytes.
        // Only yield it to a queued client, never interrupt a request or upload.
        if (_currentStatus == HC_WAIT_READ && start - _statusChange >= 250 &&
            _server.hasClient() && !_currentClient.available()) {
            closeClient();
            _currentStatus = HC_NONE;
            ++idleReleases;
        }
        handleClient();
        lastEnd = millis();
        serviced = true;
        maxHandlerMs = std::max(maxHandlerMs, lastEnd - start);
    }
private:
    bool serviced = false;
    uint32_t lastEnd = 0;
};
RadioWebServer radioWebServer(80);
File radioIconUploadFile;
bool radioIconUploadStarted = false;
uint32_t radioIconUploadStationId = 0;
size_t radioIconUploadBytes = 0;
bool radioIconUploadFailed = false;
bool radioIconUploadBusy = false;
bool stationImportPending = false;
String radioIconUploadError;
DNSServer wifiDnsServer;
bool wifiDnsActive = false;

struct NearbyWiFiNetwork {
    char ssid[33];
    int32_t rssi;
    bool open;
};

constexpr size_t MAX_NEARBY_WIFI_NETWORKS = 40;
NearbyWiFiNetwork* nearbyWiFiNetworks = nullptr;
size_t nearbyWiFiNetworkCount = 0;
bool nearbyWiFiScanComplete = false;

// ==========================================
// HARDWARE
// ==========================================
#ifdef H705_USB
board::UsbScreen display;
constexpr char audioUnavailable[] = "USB test - audio disabled";
#else
board::Display display;
constexpr char audioUnavailable[] = "I2S initialization failed";
#endif
// The LCD draws directly. The H705 presents its sprite on the next frame.
inline void markDisplayDirty() {
#ifdef H705_USB
    display.invalidate();
#endif
}
LGFX_Sprite mainTextSprite(&display);
LGFX_Sprite wifiTopBarSprite(&display);
#ifndef H705_USB
board::Touch touch;
#endif
bool mainTextSpriteReady = false;
bool wifiTopBarSpriteReady = false;

constexpr size_t SD_PATH_MAX = 256;

// ==========================================
// RADIO / AUDIO STATE
// ==========================================
bool audioInitialized = false;
AudioPlaybackState playbackState;
bool sdCardReady = false;
enum class CardState { Absent, Probing, Mounting, Ready, Removing, Ejected, Error };
CardState cardState = CardState::Absent;
bool sdWorkerReady = false, sdJobPending = false, sdEjected = false;
bool sdEjectConfirm = false, sdSuspect = false;
bool sdIndexing = false, sdRootPending = false;
uint32_t sdGeneration = 0, sdNextCheck = 0, sdCheckFailures = 0, sdMountAttempts = 0;
uint32_t sdConfirmTrack = 0;
uint64_t sdIdentity = 0;
uint32_t sdSpiMHz = 0;
const char* sdLastEvent = "Waiting for SD";
const char* sdStateName() {
    switch (cardState) {
        case CardState::Probing: return "probing";
        case CardState::Mounting: return "mounting";
        case CardState::Ready: return sdIndexing ? "indexing" : "ready";
        case CardState::Removing: return "removing";
        case CardState::Ejected: return "ejected";
        case CardState::Error: return "error";
        default: return "absent";
    }
}
void removeSdMedia(bool eject);
bool checkSdIdentity();
void handleSdEject();
void updateSdMedia(uint32_t now);
uint64_t sdCardBytes = 0;
uint64_t sdTotalBytes = 0;
uint64_t sdUsedBytes = 0;
bool sdPlaybackActive = false;
bool sdAlacPlayback = false;
uint32_t sdPlaybackStartedAt = 0;
uint32_t sdPlaybackId = 0;
uint32_t sdPlaybackOffset = 0;
bool sdPaused = false;
bool mainShowsSd = false;
char sdPlaybackPath[SD_PATH_MAX] = "";
char sdPlaybackName[128] = "";
std::unique_ptr<uint8_t, decltype(&free)> sdArtwork(nullptr, &free);
uint32_t sdArtworkSize = 0;
bool sdArtworkIsJpeg = false;
uint32_t sdArtworkVersion = 0;
bool stationVolumesDirty = false;
uint32_t lastStationVolumeChange = 0;
constexpr size_t NO_STATION = SIZE_MAX;
size_t requestedStationIndex = NO_STATION;
int selectedStationIndex = -1;
bool radioPlaybackStopped = false;
bool radioPlaybackScreenPending = false;
RadioStartup radioStartup;
uint32_t lastAudioInfoDraw = 0;
uint32_t lastAudioBufferBarUpdate = 0;
constexpr uint32_t AUDIO_BUFFER_BAR_UPDATE_MS = 250;

char streamStationName[64] = "";
char trackArtist[64] = "";
char trackAlbum[96] = "";
char trackTitle[96] = "";
char radioStatus[48] = "Waiting for WiFi";
char headerClockText[24] = "Waiting for Wi-Fi";
char codecBadgeText[24] = "WAIT";
SdPcmFormat sdPcmFormat = {};
uint16_t codecBadgeColor = 0x4208;
bool codecBadgeLocked = false;
bool codecBadgeDirty = true;
enum class CodecBadgeIcon : uint8_t {
    NONE,
    AAC,
    OGG,
    MP3,
    FLAC,
    ALAC,
    OPUS
};
CodecBadgeIcon codecBadgeIcon = CodecBadgeIcon::NONE;
constexpr const AudioBadgeAsset* codecIcons[] = {
    nullptr, &CODEC_AAC, &CODEC_OGG, &CODEC_MP3, &CODEC_FLAC, &CODEC_ALAC, &CODEC_OPUS,
};

const AudioBadgeAsset* pcmBadge(uint32_t sampleRate, uint8_t bitDepth) {
    for (const auto* badge : AUDIO_BADGES) {
        if ((sampleRate && badge->sampleRate == sampleRate) ||
            (bitDepth && badge->bitDepth == bitDepth)) return badge;
    }
    return nullptr;
}
uint32_t audioBufferSmoothedBitrate = 0;
int audioBufferBarFillWidth = -1;
uint16_t audioBufferBarFillColor = TFT_BLACK;
bool audioBufferBarVisible = false;

portMUX_TYPE audioInfoMux = portMUX_INITIALIZER_UNLOCKED;
char pendingStationName[64] = "";
char pendingStreamTitle[128] = "";
char pendingSdTitle[sizeof(trackTitle)] = "";
char pendingSdArtist[sizeof(trackArtist)] = "";
char pendingSdAlbum[sizeof(trackAlbum)] = "";
bool pendingStationNameUpdate = false;
bool pendingStreamTitleUpdate = false;

// ==========================================
// SYSTEM STATE
// ==========================================
bool wifiConnected = false;
bool touchInitialized = false;
bool wifiAPActive = false;
bool wifiCredentialsConfigured = false;
bool wifiProvisioningConnectPending = false;
bool wifiProvisioningConnectInProgress = false;
uint32_t wifiProvisioningConnectAt = 0;
uint32_t wifiProvisioningConnectStartedAt = 0;
uint32_t wifiProvisioningRestartAt = 0;
const char* wifiProvisioningError = nullptr;
uint32_t deviceHostnameRestartAt = 0;
uint32_t maintenanceRestartAt = 0;
bool wifiResetConfirmationVisible = false;
bool restoreConfirmationVisible = false;
bool restartConfirmationVisible = false;
bool wifiResetFailed = false;
bool firmwareInstallConfirmationVisible = false;
#ifdef H705_USB
bool updateDismissed = false;
enum class UpdateLabel { Check, Checking, None, Available, Error };
UpdateLabel drawnUpdateLabel = UpdateLabel::Check;
UpdateLabel briefLabel = UpdateLabel::Check;
uint32_t briefStarted = 0;

void showBriefUpdateLabel(UpdateLabel label) {
    briefLabel = label;
    briefStarted = millis();
}

UpdateLabel updateButtonLabel(FirmwareUpdateState state) {
    if (state == FirmwareUpdateState::Checking) return UpdateLabel::Checking;
    if (briefLabel != UpdateLabel::Check && millis() - briefStarted < 2200)
        return briefLabel;
    if (state == FirmwareUpdateState::Available && !updateDismissed)
        return UpdateLabel::Available;
    return UpdateLabel::Check;
}
#endif
char configuredWiFiSSID[33] = "";
char configuredWiFiPassword[65] = "";
char pendingWiFiSSID[33] = "";
char pendingWiFiPassword[65] = "";

// Ecran courant
enum ScreenMode {
    SCREEN_MAIN,
    SCREEN_MENU,
    SCREEN_SD_BROWSER,
    SCREEN_WIFI_SETUP,
    SCREEN_BOOT
};

ScreenMode currentScreen = SCREEN_MAIN;

std::atomic<uint8_t> wifiLastReason{0};
std::atomic<uint32_t> wifiDisconnects{0};
std::atomic<bool> wifiStateChanged{false};
bool wifiStartFailed = false;
bool wifiPowerSaveOff = false;
uint32_t wifiAttempts = 0;
// Event callbacks only signal link changes. The main loop owns SNTP.
std::atomic<bool> stationHasIp{false};
std::atomic<bool> networkClockReset{false};
bool networkClockActive = false;

uint32_t lastWifiCheck = 0;
uint32_t lastWifiAttempt = 0;
uint32_t lastWifiDraw = 0;
uint32_t lastClockDraw = 0;
constexpr uint8_t SERIAL_DIAGNOSTICS = 1;
constexpr uint8_t WEB_DIAGNOSTICS = 2;
constexpr uint8_t SETUP_DIAGNOSTICS = SERIAL_DIAGNOSTICS | WEB_DIAGNOSTICS;
constexpr char DIAGNOSTICS_OUTPUTS_KEY[] = "diag-outputs";
std::atomic<uint8_t> diagnosticsOutputs{SETUP_DIAGNOSTICS};

namespace {
portMUX_TYPE serialEventMux = portMUX_INITIALIZER_UNLOCKED;
char serialEvent[128] = "";
// Small handoff queue between the producers and browser polls. Longer
// history belongs to the browser. No allocation or formatting under the lock.
struct WebEvent {
    uint32_t sequence, timestamp;
    char text[sizeof(serialEvent)];
};
constexpr unsigned WEB_EVENT_COUNT = 8;
WebEvent webEvents[WEB_EVENT_COUNT]{};
uint32_t webSequence = 0;
constexpr size_t M3U_URL_COLUMNS = 68;
constexpr size_t M3U_URL_ROWS = 4;
constexpr size_t M3U_DISPLAY_URL_LENGTH = M3U_URL_COLUMNS * M3U_URL_ROWS;
struct M3uShortAttempt {
    const char* result;
    char url[41];
    uint32_t number;
};
struct M3uDiagnostic {
    const char* status = "--";
    const char* result = "--";
    char url[M3U_DISPLAY_URL_LENGTH + 1] = {};
    char playlist[58] = {};
    M3uShortAttempt earlier[2] = {};
    uint32_t number = 0;
};
M3uDiagnostic m3uDiagnostic;

}

void recordSerialDiagnostic(const char* format, ...) {
    if (!diagnosticsOutputs.load(std::memory_order_relaxed)) return;
    char message[sizeof(serialEvent)] = {};
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    portENTER_CRITICAL(&serialEventMux);
    memcpy(serialEvent, message, sizeof(serialEvent));
    if (diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS) {
        auto& event = webEvents[webSequence % WEB_EVENT_COUNT];
        event.sequence = ++webSequence;
        event.timestamp = millis();
        memcpy(event.text, message, sizeof(message));
    }
    portEXIT_CRITICAL(&serialEventMux);
}

void recordM3uDiagnostic(const char* status, const char* attemptedUrl) {
    if (!diagnosticsOutputs.load(std::memory_order_relaxed)) return;
    char captured[M3U_DISPLAY_URL_LENGTH + 1] = {};
    if (attemptedUrl && strlcpy(captured, attemptedUrl, sizeof(captured)) >= sizeof(captured)) {
        memcpy(captured + sizeof(captured) - 4, "...", 3);
    }

    portENTER_CRITICAL(&serialEventMux);
    if (attemptedUrl) {
        if (m3uDiagnostic.number) {
            m3uDiagnostic.earlier[1] = m3uDiagnostic.earlier[0];
            auto& prior = m3uDiagnostic.earlier[0];
            prior.number = m3uDiagnostic.number;
            prior.result = m3uDiagnostic.result;
            if (strlcpy(prior.url, m3uDiagnostic.url, sizeof(prior.url)) >= sizeof(prior.url)) {
                memcpy(prior.url + sizeof(prior.url) - 4, "...", 3);
            }
        }
        ++m3uDiagnostic.number;
        memcpy(m3uDiagnostic.url, captured, sizeof(captured));
    }
    m3uDiagnostic.result = status;
    m3uDiagnostic.status = status;
    portEXIT_CRITICAL(&serialEventMux);
}

void recordM3uPlaylistPhase(const char* status, const char* playlistUrl) {
    if (!diagnosticsOutputs.load(std::memory_order_relaxed)) return;
    portENTER_CRITICAL(&serialEventMux);
    m3uDiagnostic.status = status;
    if (playlistUrl && strlcpy(m3uDiagnostic.playlist, playlistUrl,
                              sizeof(m3uDiagnostic.playlist)) >= sizeof(m3uDiagnostic.playlist)) {
        memcpy(m3uDiagnostic.playlist + sizeof(m3uDiagnostic.playlist) - 4, "...", 3);
    }
    portEXIT_CRITICAL(&serialEventMux);
}

uint32_t lastTouchCheck = 0;

constexpr uint32_t WIFI_RETRY_MS = 15000;
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000;
constexpr size_t MENU_VISIBLE_STATIONS = board::amoled ? 4 : 3;
constexpr int HEADER_HEIGHT = board::amoled ? 38 : 30;
constexpr int CONTENT_Y = HEADER_HEIGHT + 1;
constexpr int MENU_CARD_X = board::amoled ? 7 : 16;
constexpr int MENU_CARD_STRIDE = board::amoled ? 132 : 96;
constexpr int MENU_CARD_Y = board::amoled ? 46 : 38;
constexpr int SD_FOLDER_CARD_Y = CONTENT_Y + 24;
constexpr int RADIO_CARD_SIZE = board::amoled ? 126 : 92;
constexpr int MENU_CARD_SIZE = board::amoled ? RADIO_CARD_SIZE : 82;
static_assert(!board::amoled || SD_FOLDER_CARD_Y + MENU_CARD_SIZE + 49 <= board::UI_HEIGHT);
constexpr int SETTINGS_CELL = board::UI_WIDTH / 4;
constexpr int SETTINGS_INSET = 2;
constexpr int SETTINGS_BUTTON_WIDTH = board::amoled ? SETTINGS_CELL - 2 * SETTINGS_INSET : 92;
constexpr int SETTINGS_BUTTON_HEIGHT = board::amoled ? SETTINGS_BUTTON_WIDTH : 69;
constexpr int FIRMWARE_UPDATE_BUTTON_X = board::amoled ? SETTINGS_INSET : 114;
constexpr int RESTART_BUTTON_X = board::amoled ? SETTINGS_INSET + SETTINGS_CELL : 216;
constexpr int WIFI_RESET_BUTTON_X = board::amoled ? SETTINGS_INSET + 2 * SETTINGS_CELL : 12;
constexpr int RESTORE_BUTTON_X = SETTINGS_INSET + 3 * SETTINGS_CELL;
constexpr int WIFI_SETUP_BUTTON_Y = board::amoled
    ? CONTENT_Y + (board::UI_HEIGHT - CONTENT_Y - SETTINGS_BUTTON_HEIGHT) / 2 : 59;
static_assert(!board::amoled || RESTORE_BUTTON_X + SETTINGS_BUTTON_WIDTH + SETTINGS_INSET == board::UI_WIDTH);
constexpr uint16_t BROWSER_BACKGROUND = board::amoled ? 0x0000 : 0x2945;
constexpr uint16_t BROWSER_PANEL = board::amoled ? 0x10E4 : 0x18E3;
constexpr uint16_t BROWSER_BORDER = board::amoled ? 0x29E8 : 0x39E8;
constexpr uint16_t BROWSER_CORAL = board::amoled ? 0x55D8 : 0xFC92;
namespace confirmation {
struct Rect {
    int x, y, w, h;
    constexpr bool contains(int px, int py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};
constexpr Rect panel = board::amoled ? Rect{24, 46, 488, 193} : Rect{28, 45, 264, 112};
constexpr Rect cancel = board::amoled ? Rect{44, 175, 214, 55} : Rect{40, 106, 112, 38};
constexpr Rect confirm = board::amoled ? Rect{278, 175, 214, 55} : Rect{168, 106, 112, 38};
// Preserve the LCD's extra touch margins around its smaller buttons.
constexpr Rect cancelHit = board::amoled ? Rect{38, 171, 226, 65} : Rect{34, 98, 124, 55};
constexpr Rect confirmHit = board::amoled ? Rect{272, 171, 226, 65} : Rect{162, 98, 124, 55};
static_assert(panel.x + panel.w <= board::UI_WIDTH && panel.y + panel.h <= board::UI_HEIGHT);
static_assert(cancelHit.x + cancelHit.w <= confirmHit.x);
static_assert(!board::amoled || SETTINGS_BUTTON_HEIGHT + WIFI_SETUP_BUTTON_Y <= board::UI_HEIGHT);
static_assert(cancelHit.contains(cancel.x + cancel.w / 2, cancel.y + cancel.h / 2));
static_assert(confirmHit.contains(confirm.x + confirm.w / 2, confirm.y + confirm.h / 2));
}

static_assert(MENU_CARD_X + (MENU_VISIBLE_STATIONS - 1) * MENU_CARD_STRIDE + RADIO_CARD_SIZE <= board::UI_WIDTH);
static_assert(MENU_CARD_Y + RADIO_CARD_SIZE + 36 <= board::UI_HEIGHT);
constexpr int MENU_TILE_HEIGHT = board::UI_HEIGHT - MENU_CARD_Y;
constexpr size_t MENU_TILE_CACHE_SIZE = MENU_VISIBLE_STATIONS + 3;
constexpr uint32_t MENU_MOTION_FRAME_MS = 25;
constexpr int RADIO_ICON_SIZE = board::amoled ? 118 : 76;
static_assert(RADIO_ICON_SIZE <= RADIO_CARD_SIZE && RADIO_CARD_SIZE <= MENU_CARD_STRIDE);
static_assert(!board::amoled || MENU_TILE_HEIGHT >= RADIO_CARD_SIZE + 6 + 29 + 26);
constexpr int MAIN_ICON_Y = board::amoled ? 40 : 33;
constexpr int MAIN_ICON_SIZE = board::amoled ? 132 : 88;
constexpr int MAIN_ICON_X = board::UI_WIDTH - MAIN_ICON_SIZE - 8;
constexpr int TRANSPORT_Y = board::amoled ? 180 : 126;
constexpr int TRANSPORT_BUTTON_WIDTH = board::amoled ? 100 : 56;
constexpr int TRANSPORT_BUTTON_STRIDE = board::amoled ? 106 : 62;
constexpr int TRANSPORT_LEFT = board::amoled ? 6 : 8;
static_assert(TRANSPORT_ICON_WIDTH <= TRANSPORT_BUTTON_WIDTH);
static_assert(TRANSPORT_LEFT + 4 * TRANSPORT_BUTTON_STRIDE + TRANSPORT_BUTTON_WIDTH <= board::UI_WIDTH);
static_assert(TRANSPORT_ICON_HEIGHT <= board::UI_HEIGHT - TRANSPORT_Y);
constexpr int VOLUME_TRACK_LEFT = 26;
constexpr int VOLUME_TRACK_RIGHT = 204;
constexpr int VOLUME_TRACK_Y = 91;
constexpr int VOLUME_MUTE_X = 232;
constexpr int VOLUME_MUTE_Y = 51;
constexpr int VOLUME_MUTE_TOUCH_LEFT = 224;
bool volumePanelOpen = false;
bool volumeDragging = false;
constexpr int AUDIO_BUFFER_BAR_X = 10;
constexpr int AUDIO_BUFFER_BAR_Y = board::amoled ? 170 : 117;
constexpr int AUDIO_BUFFER_BAR_WIDTH = 52;
constexpr int AUDIO_BUFFER_BAR_HEIGHT = 4;
constexpr uint16_t AUDIO_BUFFER_BAR_TRACK_COLOR = 0x422A;
constexpr uint16_t AUDIO_BUFFER_BAR_SAFE_COLOR = 0x36A4;
constexpr float AUDIO_BUFFER_BAR_FULL_SCALE_SECONDS = 10.0f;
constexpr float AUDIO_BUFFER_BAR_WARNING_SECONDS = 1.5f;
constexpr float AUDIO_BUFFER_BAR_SAFE_SECONDS = 3.0f;
constexpr int MAIN_TEXT_X = board::amoled ? 18 : 10;
constexpr int MAIN_TEXT_WIDTH = MAIN_ICON_X - MAIN_TEXT_X;
constexpr int MAIN_TEXT_HEIGHT = board::amoled ? 28 : 18;
constexpr int MARQUEE_GAP = 24;
constexpr uint32_t MARQUEE_START_DELAY_MS = 900;
constexpr uint32_t MARQUEE_STEP_MS = 40;
constexpr int MENU_SWIPE_THRESHOLD = 30;

struct MarqueeLine {
    char text[sizeof(trackArtist) + sizeof(" - ") + sizeof(trackAlbum) - 2] = "";
    int32_t textWidth = 0;
    int32_t offset = 0;
    uint32_t nextStep = 0;
    bool initialized = false;
};

MarqueeLine radioMarquee;
MarqueeLine artistMarquee;
MarqueeLine titleMarquee;
LGFX_Sprite menuTileSprites[MENU_TILE_CACHE_SIZE];
LGFX_Sprite menuCarouselFrame;
int menuTileStationIndices[MENU_TILE_CACHE_SIZE] =
    {-1, -1, -1, -1, -1, -1};
uint32_t menuTileStationIds[MENU_TILE_CACHE_SIZE] = {};
bool menuTileSelected[MENU_TILE_CACHE_SIZE] = {};
bool menuTileCacheReady = false;
bool menuCarouselFrameReady = false;

// ==========================================
// TOUCH HOME BUTTON
// ==========================================
bool homePending = false;
uint32_t lastHomeToggle = 0;
size_t menuFirstStation = 0;
bool menuTouchActive = false;
bool menuTouchMoved = false;
bool menuIgnoreTouchUntilRelease = false;
bool wifiSetupTouchActive = false;
uint16_t menuTouchStartX = 0;
uint16_t menuTouchStartY = 0;
uint16_t menuTouchLastX = 0;
uint32_t menuTouchStartAt = 0;
uint32_t menuTouchLastSampleAt = 0;
float menuScrollPositionPx = 0.0f;
float menuTouchStartScrollPx = 0.0f;
float menuScrollVelocity = 0.0f;
float menuSnapTargetPx = 0.0f;
uint32_t menuMotionLastAt = 0;
bool menuMotionActive = false;
bool menuSnapActive = false;

constexpr uint32_t TOUCH_SCAN_MS = board::amoled ? 15 : 40;
uint32_t touchScanIntervalMs() {
    return board::amoled && currentScreen == SCREEN_WIFI_SETUP ? 10 : TOUCH_SCAN_MS;
}
constexpr uint32_t TOUCH_DEBOUNCE_MS = 450;

#ifdef H705_USB
// CST816T reports Home on every poll while held, with zero normal points.
// Require a quiet startup and a stable release before another Home press.
struct H705TouchGate {
    static constexpr uint8_t releaseScans = (200 + TOUCH_SCAN_MS - 1) / TOUCH_SCAN_MS;
    uint8_t idleNeeded = releaseScans;
    unsigned presses = 0, invalid = 0;
    int lastX = -1, lastY = -1;
    bool down = false;
    unsigned homeSamples = 0, blocked = 0, toggles = 0, contacts = 0;
    bool accept(bool home, bool point) {
        // Only filter Home. Always forward screen contacts and releases.
        if (!home) {
            if (point && !down) ++presses;
            down = point;
            if (point) ++contacts;
            else if (idleNeeded) --idleNeeded;
            return true;
        }
        ++homeSamples;
        const bool armed = idleNeeded == 0;
        idleNeeded = releaseScans;
        if (!armed) ++blocked;
        return armed;
    }
};
H705TouchGate touchGate;

// One action per physical contact, including across dialog redraws.
struct SettingsTap {
    bool down = false;
    uint8_t released = 0;
    bool pressed(bool contact) {
        if (!contact) {
            if (down && ++released >= 5) down = false;
            return false;
        }
        released = 0;
        const bool first = !down;
        down = true;
        return first;
    }
};
SettingsTap settingsTap;
#endif

// Callback du bouton tactile Home
void onHomeButton(void* userData) {
    (void)userData;
    homePending = true;
}

void getScreenTouchPosition(const TouchPoints& points,
                            uint16_t& screenX,
                            uint16_t& screenY) {
    const TouchPoint& point = points.getPoint(0);
#ifdef H705_USB
    screenX = point.x;
    screenY = point.y;
#else
    const uint16_t screenHeight =
        static_cast<uint16_t>(display.height());
    screenX = point.y;
    screenY = point.x < screenHeight
        ? screenHeight - 1 - point.x
        : 0;
#endif
}

// ==========================================
// WIFI EVENTS
// ==========================================
void onWifiEvent(WiFiEvent_t event,
                 WiFiEventInfo_t info) {

    switch (event) {
        case ARDUINO_EVENT_WIFI_STA_LOST_IP:
        case ARDUINO_EVENT_WIFI_STA_STOP:
        case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
            stationHasIp.store(false);
            wifiStateChanged.store(true);
            networkClockReset.store(true);
            if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
                const unsigned reason = info.wifi_sta_disconnected.reason;
                wifiLastReason.store(reason);
                ++wifiDisconnects;
                recordSerialDiagnostic("[WiFi] Disconnected: %u\n", reason);
            }
            break;

        case ARDUINO_EVENT_WIFI_STA_START:
            recordSerialDiagnostic("[WiFi] Radio started");
            break;

        case ARDUINO_EVENT_WIFI_STA_CONNECTED:
            recordSerialDiagnostic("[WiFi] Associated");
            break;

        case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            stationHasIp.store(info.got_ip.ip_info.ip.addr != 0);
            wifiStateChanged.store(true);
            recordSerialDiagnostic("[WiFi] Got IP");
            break;

        default:
            break;
    }
}

// ==========================================
// WIFI SIGNAL - 5 LEVELS
// ==========================================
int getWifiLevel(int rssi) {

    if (rssi >= -50) return 5;
    if (rssi >= -60) return 4;
    if (rssi >= -67) return 3;
    if (rssi >= -70) return 2;
    if (rssi >= -80) return 1;

    return 0;
}

// ==========================================
// WIFI INDICATOR
// ==========================================
enum TopBarInk : uint8_t { BarBlack, BarCoral, BarGrey };
constexpr uint16_t TOP_BAR_COLORS[] = {
    TFT_BLACK, BROWSER_CORAL, TFT_DARKGREY
};

constexpr uint32_t SD_NOTICE_MS = 3000;
uint32_t sdNoticeStartedAt = 0;
bool sdNoticeVisible = false;
const char* sdNotice = SD_RATE_ERROR;

void drawTopBar() {
    markDisplayDirty();
    constexpr int WIFI_BARS_X = board::UI_WIDTH - (board::amoled ? 46 : 30);
    constexpr int WIFI_BAR_WIDTH = board::amoled ? 6 : 4;
    constexpr int WIFI_BAR_STRIDE = board::amoled ? 8 : 6;
    constexpr int WIFI_BAR_HEIGHTS[5] = {4, 7, 10, 13, 16};

    LGFX_Sprite* frame = wifiTopBarSpriteReady
        ? &wifiTopBarSprite
        : nullptr;
    const auto ink = [frame](TopBarInk index) -> uint16_t {
        return frame ? static_cast<uint16_t>(index) : TOP_BAR_COLORS[index];
    };
    if (frame) {
        frame->fillSprite(ink(BarBlack));
    } else {
        display.fillRect(0, 0, board::UI_WIDTH, HEADER_HEIGHT, TFT_BLACK);
    }

    LovyanGFX* canvas = frame
        ? static_cast<LovyanGFX*>(frame)
        : &display;
    canvas->setFont(board::amoled ? &lgfx::fonts::Font4 : &lgfx::fonts::Font2);
    canvas->setTextSize(1);
    canvas->setTextColor(ink(BarCoral), ink(BarBlack));
    // Fit long IPv4 addresses without reducing the height of the digits.
    const auto fitText = [canvas](const char* text, int width) {
        if (!board::amoled) return;
        canvas->setTextSize(1);
        const int measured = canvas->textWidth(text);
        if (measured > width) canvas->setTextSize(float(width - 2) / measured, 1);
    };
    constexpr int textY = board::amoled ? 6 : 8;
    canvas->setTextDatum(top_left);
    if (sdNoticeVisible) {
        fitText(sdNotice, board::UI_WIDTH - 16);
        canvas->drawString(sdNotice, (board::UI_WIDTH - canvas->textWidth(sdNotice)) / 2, textY);
    } else {
        fitText(headerClockText, wifiConnected ? 192 : WIFI_BARS_X - 20);
        canvas->drawString(headerClockText, 10, textY);

        const bool connected = wifiConnected;
        int level = 0;
        if (connected) {
            const int rssi = WiFi.RSSI();
            char signalStrength[16];
            snprintf(signalStrength, sizeof(signalStrength), "%d dBm", rssi);
            const IPAddress ip = WiFi.localIP();
            char address[16];
            snprintf(address, sizeof(address), "%u.%u.%u.%u",
                     ip[0], ip[1], ip[2], ip[3]);

            const int addressX = board::amoled ? 214 : 22 + canvas->textWidth(headerClockText);
            fitText(signalStrength, 100);
            const int signalX =
                WIFI_BARS_X - canvas->textWidth(signalStrength) - 8;
            const int addressWidth = signalX - addressX - 8;
            if (addressWidth > 0) {
                fitText(address, addressWidth);
                canvas->setClipRect(addressX, 0, addressWidth, HEADER_HEIGHT);
                canvas->drawString(address, addressX, textY);
                canvas->clearClipRect();
            }
            fitText(signalStrength, 100);
            canvas->drawString(signalStrength, signalX, textY);
            level = getWifiLevel(rssi);
        }

        for (int i = 0; i < 5; ++i) {
            const int x = WIFI_BARS_X + i * WIFI_BAR_STRIDE;
            const int height = board::amoled ? 7 + 5 * i : WIFI_BAR_HEIGHTS[i];
            const uint16_t color = ink(i < level ? BarCoral : BarGrey);
            canvas->fillRect(
                x, (board::amoled ? 32 : 26) - height, WIFI_BAR_WIDTH, height, color);
        }
    }

    if (!frame && board::amoled) {
        display.setFont(&lgfx::fonts::Font2);
        display.setTextSize(1);
    }
    if (frame) {
        frame->pushSprite(&display, 0, 0);
    }
}

void showSdNotice(const char* notice = SD_RATE_ERROR) {
    sdNotice = notice;
    sdNoticeStartedAt = millis();
    sdNoticeVisible = true;
    drawTopBar();
}

void drawWifiStatus() {
    drawTopBar();
}

// ==========================================
// DATE / TIME - HEADER
// ==========================================
bool readLocalClock(struct tm& timeInfo) {
    // getLocalTime(..., 0) still sleeps when the clock is unset after power loss.
    const time_t now = time(nullptr);
    return localtime_r(&now, &timeInfo) && timeInfo.tm_year > 2016 - 1900;
}

void drawClock() {

    static char lastDisplayed[24] = "";
    char currentDisplay[24];

    struct tm timeInfo;

    if (!wifiConnected && wifiCredentialsConfigured) {
        strcpy(currentDisplay, wifiStartFailed ? "Wi-Fi retry pending" : "Connecting to Wi-Fi");
    } else if (!readLocalClock(timeInfo)) {
        snprintf(currentDisplay,
                 sizeof(currentDisplay),
                 "%s", wifiAPActive ? "Wi-Fi setup" : "NTP...");
    } else {
        strftime(
            currentDisplay,
            sizeof(currentDisplay),
            "%d.%m.%y %H:%M",
            &timeInfo
        );
    }

    if (strcmp(currentDisplay, lastDisplayed) == 0) {
        return;
    }

    strcpy(lastDisplayed, currentDisplay);
    snprintf(headerClockText, sizeof(headerClockText), "%s", currentDisplay);
    drawTopBar();
}

// ==========================================
// MAIN SCREEN STATUS
// ==========================================
void showStatus(const char* message,
                uint16_t color) {

    if (currentScreen != SCREEN_MAIN || volumePanelOpen) return;

    markDisplayDirty();
    constexpr int statusWidth = MAIN_TEXT_WIDTH;
    display.fillRect(MAIN_TEXT_X, board::amoled ? 111 : 69, statusWidth, MAIN_TEXT_HEIGHT, TFT_BLACK);
    display.setTextColor(color, TFT_BLACK);
    display.setClipRect(MAIN_TEXT_X, board::amoled ? 111 : 69, statusWidth, MAIN_TEXT_HEIGHT);
    display.drawString(message, MAIN_TEXT_X, board::amoled ? 111 : 69);
    display.clearClipRect();
}

void drawMainScreen();
void setScreenMode(ScreenMode mode);
void drawWiFiSetupScreen();
bool radioIsPlaying();
void selectRadio(size_t stationIndex);
const char* playSdFile(const char* path, bool automatic = false);
void cancelSdNavigation();
bool prepareSdArtwork(const char* path);
uint32_t sdTrackDuration();
void requestAdjacentSdTrack(int direction);
bool sdNavigationPending();
void drawTransport();
void drawVolumeLevel();
void initSdCard();
void getStationInitials(const char* name, char initials[3]);
void drawPlaybackArtwork(const RadioStation* station, const char* initials);
bool drawStationArtwork(LovyanGFX& target, uint32_t stationId,
                        int x, int y, int size, bool removeInvalid = true);
void resetCodecBadge();
void drawMenuScreen(bool reusePreparedTiles = false);
void drawSdBrowserScreen();
void invalidateMenuTileCache();
void drawMenuCarousel();

template <typename Command>
void runPlayerCommand(Command command) {
    if (!audioInitialized) return;
    runAudioCommand(command);
    playbackState = audioPlaybackState();
}

void stopPlayerAudio() {
    if (radioStartup.request) requestRadioStream(nullptr);
    radioStartup = {};
    runPlayerCommand([](Audio& audio) {
        discardRadioRequest();
        audio.stopSong();
        audio.sdPaused.store(false, std::memory_order_release);
        setAudioFeeding(true);
        audio.clearM3uTrial();
    });
}

bool setSdPaused(bool paused) {
    if (!sdPlaybackActive || !playbackState.running) return false;
    if (sdPaused == paused) return true;
    runPlayerCommand([paused](Audio& audio) {
        audio.sdPaused.store(paused, std::memory_order_release);
        setAudioFeeding(!paused);
    });
    sdPaused = paused;
    if (paused) cancelSdNavigation();
    drawTransport();
    return true;
}

void setRadioStatus(const char* message, bool redraw = true) {
    snprintf(radioStatus, sizeof(radioStatus), "%s", message);

    if (redraw && currentScreen == SCREEN_MAIN) {
        showStatus(radioStatus, TFT_YELLOW);
    }
}

void finishSdPlayback(const char* status, bool redraw = true) {
    sdPlaybackActive = false;
    sdPaused = false;
    sdArtwork.reset();
    sdAlacPlayback = false;
    radioPlaybackStopped = true;
    trackTitle[0] = '\0';
    trackArtist[0] = '\0';
    trackAlbum[0] = '\0';
    resetCodecBadge();
    setRadioStatus(status, false);
    if (redraw && currentScreen == SCREEN_MAIN) drawMainScreen();
    else if (redraw && currentScreen == SCREEN_SD_BROWSER) drawSdBrowserScreen();
}

void stopPlayback() {
    cancelSdNavigation();
    volumePanelOpen = volumeDragging = false;
    selectedStationIndex = -1;
    radioPlaybackScreenPending = false;
    if (!sdPlaybackActive && audioInitialized) {
        requestRadioStream(nullptr);
        radioStartup = {};
    }
    streamStationName[0] = '\0';
    if (mainShowsSd) {
        sdPlaybackPath[0] = '\0';
        sdPlaybackName[0] = '\0';
    }
    finishSdPlayback("Playback stopped", false);
    if (audioInitialized && mainShowsSd) stopPlayerAudio();
    portENTER_CRITICAL(&audioInfoMux);
    pendingStationNameUpdate = false;
    pendingStreamTitleUpdate = false;
    portEXIT_CRITICAL(&audioInfoMux);
    if (currentScreen == SCREEN_MAIN) drawMainScreen();
    else if (currentScreen == SCREEN_SD_BROWSER) drawSdBrowserScreen();
    else if (currentScreen == SCREEN_MENU) drawMenuCarousel();
}

void onAudioInfo(Audio::msg_t message) {
    if (message.e == Audio::evt_id3data && message.msg) {
        const char* tag = message.msg;
        const bool title = strncasecmp(tag, "title=", 6) == 0 ||
                           strncasecmp(tag, "title:", 6) == 0;
        const bool artist = strncasecmp(tag, "artist=", 7) == 0 ||
                            strncasecmp(tag, "artist:", 7) == 0 ||
                            strncasecmp(tag, "author=", 7) == 0 ||
                            strncasecmp(tag, "author:", 7) == 0;
        const bool album = strncasecmp(tag, "album=", 6) == 0 ||
                           strncasecmp(tag, "album:", 6) == 0 ||
                           strncasecmp(tag, "album/movie/show title:", 23) == 0;
        if (!title && !artist && !album) return;
        const char* value = tag + (title ? 6 : 7);
        if (album) value = tag + (tag[5] == '/' ? 23 : 6);
        while (*value == ' ' || *value == '\t') ++value;
        if (!*value) return;
        portENTER_CRITICAL(&audioInfoMux);
        if (title) strlcpy(pendingSdTitle, value, sizeof(pendingSdTitle));
        else if (artist) strlcpy(pendingSdArtist, value, sizeof(pendingSdArtist));
        else strlcpy(pendingSdAlbum, value, sizeof(pendingSdAlbum));
        portEXIT_CRITICAL(&audioInfoMux);
    } else if (message.e == Audio::evt_name && message.msg) {
        char stationName[sizeof(pendingStationName)] = {};
        snprintf(stationName, sizeof(stationName),
                 "%s", message.msg);

        portENTER_CRITICAL(&audioInfoMux);
        memcpy(pendingStationName, stationName, sizeof(stationName));
        pendingStationNameUpdate = true;
        portEXIT_CRITICAL(&audioInfoMux);
    } else if (message.e == Audio::evt_streamtitle && message.msg) {
        char streamTitle[sizeof(pendingStreamTitle)] = {};
        snprintf(streamTitle, sizeof(streamTitle),
                 "%s", message.msg);

        portENTER_CRITICAL(&audioInfoMux);
        memcpy(pendingStreamTitle, streamTitle, sizeof(streamTitle));
        pendingStreamTitleUpdate = true;
        portEXIT_CRITICAL(&audioInfoMux);
    }
}

void updateAudioMetadata() {
    char stationName[sizeof(pendingStationName)];
    char streamTitle[sizeof(pendingStreamTitle)];
    bool stationNameUpdated;
    bool streamTitleUpdated;

    bool sdLabelsChanged = false;
    portENTER_CRITICAL(&audioInfoMux);
    stationNameUpdated = pendingStationNameUpdate;
    streamTitleUpdated = pendingStreamTitleUpdate;

    if (stationNameUpdated) {
        snprintf(stationName, sizeof(stationName), "%s",
                 pendingStationName);
        pendingStationNameUpdate = false;
    }
    if (streamTitleUpdated) {
        snprintf(streamTitle, sizeof(streamTitle), "%s",
                 pendingStreamTitle);
        pendingStreamTitleUpdate = false;
    }
    if (sdPlaybackActive) {
        sdLabelsChanged = pendingSdTitle[0] || pendingSdArtist[0];
        if (pendingSdTitle[0]) strlcpy(trackTitle, pendingSdTitle, sizeof(trackTitle));
        if (pendingSdArtist[0]) strlcpy(trackArtist, pendingSdArtist, sizeof(trackArtist));
        if (pendingSdAlbum[0]) strlcpy(trackAlbum, pendingSdAlbum, sizeof(trackAlbum));
    }
    pendingSdTitle[0] = '\0';
    pendingSdArtist[0] = '\0';
    pendingSdAlbum[0] = '\0';
    portEXIT_CRITICAL(&audioInfoMux);
    if (sdLabelsChanged && currentScreen == SCREEN_SD_BROWSER) drawSdBrowserScreen();

    if (sdPlaybackActive || radioPlaybackStopped || !radioStartup.request ||
        playbackState.radioRequest != radioStartup.request) return;

    if (stationNameUpdated) {
        snprintf(streamStationName, sizeof(streamStationName), "%s",
                 stationName);
    }

    if (streamTitleUpdated) {
        const char* separator = strstr(streamTitle, " - ");
        if (separator) {
            size_t artistLength = separator - streamTitle;
            if (artistLength >= sizeof(trackArtist)) {
                artistLength = sizeof(trackArtist) - 1;
            }
            memcpy(trackArtist, streamTitle, artistLength);
            trackArtist[artistLength] = '\0';
            snprintf(trackTitle, sizeof(trackTitle), "%s",
                     separator + 3);
        } else {
            trackArtist[0] = '\0';
            snprintf(trackTitle, sizeof(trackTitle), "%s", streamTitle);
        }
    }
}

void clearAudioBufferBar(bool forceRedraw) {
    if (audioBufferBarVisible || forceRedraw) {
        markDisplayDirty();
        display.fillRect(
            AUDIO_BUFFER_BAR_X, AUDIO_BUFFER_BAR_Y,
            AUDIO_BUFFER_BAR_WIDTH, AUDIO_BUFFER_BAR_HEIGHT,
            TFT_BLACK);
    }
    audioBufferBarVisible = false;
    audioBufferBarFillWidth = -1;
    audioBufferBarFillColor = TFT_BLACK;
}

void updateAudioBufferBar(uint32_t now, bool forceRedraw = false) {
    if (currentScreen != SCREEN_MAIN || volumePanelOpen || sdPlaybackActive) return;
    if (!forceRedraw &&
        now - lastAudioBufferBarUpdate < AUDIO_BUFFER_BAR_UPDATE_MS) {
        return;
    }
    lastAudioBufferBarUpdate = now;

    const bool shouldShow =
        selectedStationIndex >= 0 &&
        codecBadgeIcon != CodecBadgeIcon::NONE;
    const uint32_t capacity = playbackState.bufferCapacity;
    if (!shouldShow || capacity == 0) {
        audioBufferSmoothedBitrate = 0;
        clearAudioBufferBar(forceRedraw);
        return;
    }

    const uint32_t reportedBitrate = playbackState.buffers.bytesPerSec * 8;
    if (reportedBitrate > 0) {
        audioBufferSmoothedBitrate = audioBufferSmoothedBitrate == 0
            ? reportedBitrate
            : static_cast<uint32_t>(
                  (static_cast<uint64_t>(audioBufferSmoothedBitrate) * 7 +
                   reportedBitrate) / 8);
    }

    if (audioBufferSmoothedBitrate == 0) {
        clearAudioBufferBar(forceRedraw);
        return;
    }

    const uint32_t filled = min(playbackState.bufferFilled, capacity);
    const float bufferedSeconds =
        (static_cast<float>(PlaybackBuffer::usable(filled, playbackState.buffers.block)) * 8.0f) /
        static_cast<float>(audioBufferSmoothedBitrate);
    const float scale = min(
        bufferedSeconds, AUDIO_BUFFER_BAR_FULL_SCALE_SECONDS);
    const int fillWidth = static_cast<int>(
        scale * AUDIO_BUFFER_BAR_WIDTH /
        AUDIO_BUFFER_BAR_FULL_SCALE_SECONDS);
    const uint16_t fillColor =
        bufferedSeconds < AUDIO_BUFFER_BAR_WARNING_SECONDS
            ? TFT_RED
            : bufferedSeconds < AUDIO_BUFFER_BAR_SAFE_SECONDS
                ? TFT_ORANGE
                : AUDIO_BUFFER_BAR_SAFE_COLOR;

    if (!forceRedraw &&
        audioBufferBarVisible &&
        fillWidth == audioBufferBarFillWidth &&
        fillColor == audioBufferBarFillColor) {
        return;
    }

    markDisplayDirty();
    display.fillRect(
        AUDIO_BUFFER_BAR_X, AUDIO_BUFFER_BAR_Y,
        AUDIO_BUFFER_BAR_WIDTH, AUDIO_BUFFER_BAR_HEIGHT,
        AUDIO_BUFFER_BAR_TRACK_COLOR);
    if (fillWidth > 0) {
        display.fillRect(
            AUDIO_BUFFER_BAR_X, AUDIO_BUFFER_BAR_Y,
            static_cast<uint32_t>(fillWidth), AUDIO_BUFFER_BAR_HEIGHT,
            fillColor);
    }
    audioBufferBarFillWidth = fillWidth;
    audioBufferBarFillColor = fillColor;
    audioBufferBarVisible = true;
}

constexpr int AUDIO_BADGE_X = 10;
constexpr int AUDIO_BADGE_Y = board::amoled ? 143 : 89;
static_assert(AUDIO_BADGE_Y + AUDIO_BADGE_HEIGHT <= AUDIO_BUFFER_BAR_Y);
static_assert(AUDIO_BUFFER_BAR_Y + AUDIO_BUFFER_BAR_HEIGHT <= TRANSPORT_Y);
constexpr int AUDIO_BADGE_GAP = 3;
static_assert(AUDIO_BADGE_X + 3 * AUDIO_BADGE_WIDTH + 2 * AUDIO_BADGE_GAP <= MAIN_ICON_X,
              "Audio badges must fit beside the station artwork");

int drawAudioBadge(const AudioBadgeAsset& badge, int x) {
    display.pushImage(x, AUDIO_BADGE_Y, AUDIO_BADGE_WIDTH, AUDIO_BADGE_HEIGHT, badge.lcd);
    return x + AUDIO_BADGE_WIDTH + AUDIO_BADGE_GAP;
}

int drawPcmBadge(const AudioBadgeAsset* badge, const char* fallback, int x) {
    if (badge) return drawAudioBadge(*badge, x);
    display.setFont(&lgfx::fonts::Font0);
    display.setTextDatum(middle_center);
    display.drawString(fallback, x + AUDIO_BADGE_WIDTH / 2,
                       AUDIO_BADGE_Y + AUDIO_BADGE_HEIGHT / 2);
    display.setTextDatum(top_left);
    display.setFont(&lgfx::fonts::Font2);
    return x + AUDIO_BADGE_WIDTH + AUDIO_BADGE_GAP;
}

void drawSdPcmBadges(const SdPcmFormat& format, int x) {
    if (format.sampleRate) {
        char rate[16];
        snprintf(rate, sizeof(rate), "%g kHz", format.sampleRate / 1000.0);
        x = drawPcmBadge(pcmBadge(format.sampleRate, 0), rate, x);
    }
    if (format.bitDepth) {
        char depth[10];
        snprintf(depth, sizeof(depth), "%u bit", unsigned(format.bitDepth));
        drawPcmBadge(pcmBadge(0, format.bitDepth), depth, x);
    }
}

bool sdSelectionCleared() {
    return mainShowsSd && !sdPlaybackPath[0];
}

// Keep requestedStationIndex as a replay target, separate from visible selection.
bool stationUnavailable() {
    return !mainShowsSd && radioPlaybackStopped && !strcmp(radioStatus, "Station unavailable");
}

size_t visibleStationIndex() {
    return !mainShowsSd && !sdPlaybackActive && (!radioPlaybackStopped || stationUnavailable()) &&
           requestedStationIndex < radioStationCount ? requestedStationIndex : NO_STATION;
}

bool canStopPlayback() {
    return sdPlaybackActive || (!radioPlaybackStopped && visibleStationIndex() != NO_STATION);
}

void drawAudioInfo() {
    if (radioPlaybackStopped || sdSelectionCleared()) return;
    constexpr uint16_t BITRATES[] = {32, 64, 128, 160, 192, 224, 320};
    if ((!codecBadgeLocked || sdPlaybackActive) &&
        (selectedStationIndex >= 0 || sdPlaybackActive)) {
        const char* codec = sdPlaybackActive && sdAlacPlayback
            ? "ALAC" : playbackState.codec;
        if (codec && codec[0] && strcmp(codec, "unknown") != 0) {
            uint16_t color = 0x4208;
            CodecBadgeIcon icon = CodecBadgeIcon::NONE;
            if (strcmp(codec, "MP3") == 0) {
                color = TFT_BLUE;
                icon = CodecBadgeIcon::MP3;
            } else if (strcmp(codec, "AAC") == 0 ||
                       strcmp(codec, "M4A") == 0) {
                color = 0x781F;
                icon = CodecBadgeIcon::AAC;
            } else if (strcmp(codec, "FLAC") == 0) {
                color = 0x9018;
                icon = CodecBadgeIcon::FLAC;
            } else if (strcmp(codec, "ALAC") == 0) {
                icon = CodecBadgeIcon::ALAC;
            } else if (strcmp(codec, "OPUS") == 0) {
                icon = CodecBadgeIcon::OPUS;
            } else if (strcmp(codec, "VORBIS") == 0 ||
                       strcmp(codec, "OGG") == 0) {
                color = TFT_ORANGE;
                icon = CodecBadgeIcon::OGG;
            }

            char updatedText[sizeof(codecBadgeText)];
            const uint32_t bitrate =
                static_cast<uint32_t>(playbackState.bitrate / 1000);
            uint16_t shownBitrate = 0;
            if (!sdPlaybackActive && bitrate > 0) {
                uint32_t nearestDistance = UINT32_MAX;
                for (uint16_t option : BITRATES) {
                    const uint32_t distance = bitrate > option
                        ? bitrate - option
                        : option - bitrate;
                    if (distance < nearestDistance) {
                        nearestDistance = distance;
                        shownBitrate = option;
                    }
                }
            }

            if (sdPlaybackActive) {
                if (icon == CodecBadgeIcon::FLAC || icon == CodecBadgeIcon::ALAC) {
                    if (sdPcmFormat.sampleRate && sdPcmFormat.bitDepth) {
                        snprintf(updatedText, sizeof(updatedText), "%g kHz / %u-bit",
                                 sdPcmFormat.sampleRate / 1000.0, unsigned(sdPcmFormat.bitDepth));
                    } else {
                        snprintf(updatedText, sizeof(updatedText), "-- kHz / -- bit");
                    }
                } else if (icon == CodecBadgeIcon::NONE) {
                    snprintf(updatedText, sizeof(updatedText), "%s", codec);
                } else if (bitrate) {
                    snprintf(updatedText, sizeof(updatedText), "%lu kbps",
                             static_cast<unsigned long>(bitrate));
                } else {
                    snprintf(updatedText, sizeof(updatedText), "-- kbps");
                }
            } else if (shownBitrate) {
                if (icon == CodecBadgeIcon::NONE) {
                    snprintf(updatedText, sizeof(updatedText), "%s%u",
                             codec, shownBitrate);
                } else {
                    snprintf(updatedText, sizeof(updatedText), "%u kbps",
                             shownBitrate);
                }
                codecBadgeLocked = true;
            } else if (icon == CodecBadgeIcon::NONE) {
                snprintf(updatedText, sizeof(updatedText), "%s--", codec);
            } else {
                snprintf(updatedText, sizeof(updatedText), "-- kbps");
            }
            if (strcmp(codecBadgeText, updatedText) != 0 ||
                codecBadgeColor != color || codecBadgeIcon != icon) {
                snprintf(codecBadgeText, sizeof(codecBadgeText), "%s",
                         updatedText);
                codecBadgeColor = color;
                codecBadgeIcon = icon;
                codecBadgeDirty = true;
            }
        }
    }

    if (currentScreen != SCREEN_MAIN || volumePanelOpen || !codecBadgeDirty) return;
    markDisplayDirty();

    display.fillRect(10, AUDIO_BADGE_Y, MAIN_ICON_X - 10, AUDIO_BADGE_HEIGHT, TFT_BLACK);
    if (const auto* icon = codecIcons[static_cast<size_t>(codecBadgeIcon)]) {
        display.startWrite();
        const int x = drawAudioBadge(*icon, AUDIO_BADGE_X);
        display.setTextColor(TFT_WHITE, TFT_BLACK);
        if (sdPlaybackActive && (sdPcmFormat.sampleRate || sdPcmFormat.bitDepth)) {
            drawSdPcmBadges(sdPcmFormat, x);
        } else {
            display.drawString(codecBadgeText, x + 4, AUDIO_BADGE_Y + 4);
        }
        display.endWrite();
    } else {
        display.fillRoundRect(10, AUDIO_BADGE_Y + 2, 78, 20, 4, codecBadgeColor);
        display.setTextColor(TFT_WHITE, codecBadgeColor);
        display.drawString(codecBadgeText, 16, AUDIO_BADGE_Y + 4);
    }
    codecBadgeDirty = false;
    updateAudioBufferBar(millis(), true);
}

void resetCodecBadge() {
    snprintf(codecBadgeText, sizeof(codecBadgeText), "WAIT");
    codecBadgeColor = 0x4208;
    codecBadgeLocked = false;
    codecBadgeDirty = true;
    codecBadgeIcon = CodecBadgeIcon::NONE;
    audioBufferSmoothedBitrate = 0;
}

void drawMarqueeLine(MarqueeLine& line, const char* text, int y,
                     uint32_t now, bool forceRedraw) {
    bool changed = !line.initialized || strcmp(line.text, text) != 0;
    if (changed) {
        snprintf(line.text, sizeof(line.text), "%s", text);
        display.setFont(board::amoled ? &lgfx::fonts::Font4 : &lgfx::fonts::Font2);
        display.setTextSize(1);
        line.textWidth = display.textWidth(line.text);
        line.offset = 0;
        line.nextStep = now + MARQUEE_START_DELAY_MS;
        line.initialized = true;
        forceRedraw = true;
    }

    const bool scrolls = line.textWidth > MAIN_TEXT_WIDTH;
    if (scrolls && !forceRedraw &&
        static_cast<int32_t>(now - line.nextStep) >= 0) {
        const int32_t cycleWidth = line.textWidth + MARQUEE_GAP;
        ++line.offset;
        if (line.offset >= cycleWidth) {
            line.offset = 0;
            line.nextStep = now + MARQUEE_START_DELAY_MS;
        } else {
            line.nextStep = now + MARQUEE_STEP_MS;
        }
        forceRedraw = true;
    }

    if (!forceRedraw) return;
    markDisplayDirty();

    LGFX_Sprite* target = mainTextSpriteReady ? &mainTextSprite : nullptr;
    if (target) {
        target->fillSprite(0);
        target->setFont(board::amoled ? &lgfx::fonts::Font4 : &lgfx::fonts::Font2);
        target->setTextSize(1);
        target->setTextColor(1, 0);
        target->setClipRect(0, 0, MAIN_TEXT_WIDTH, MAIN_TEXT_HEIGHT);
    } else {
        display.fillRect(
            MAIN_TEXT_X, y, MAIN_TEXT_WIDTH, MAIN_TEXT_HEIGHT, TFT_BLACK);
        display.setTextColor(TFT_WHITE, TFT_BLACK);
        display.setClipRect(
            MAIN_TEXT_X, y, MAIN_TEXT_WIDTH, MAIN_TEXT_HEIGHT);
    }

    LovyanGFX* canvas = target ? static_cast<LovyanGFX*>(target) : &display;
    const int textX = target ? 0 : MAIN_TEXT_X;
    if (scrolls) {
        const int32_t cycleWidth = line.textWidth + MARQUEE_GAP;
        canvas->drawString(line.text, textX - line.offset, target ? 0 : y);
        canvas->drawString(
            line.text, textX - line.offset + cycleWidth, target ? 0 : y);
    } else {
        canvas->drawString(line.text, textX, target ? 0 : y);
    }

    if (target) {
        target->clearClipRect();
        target->pushSprite(MAIN_TEXT_X, y);
    } else {
        display.clearClipRect();
    }
}

bool radioIsPlaying() {
    if (!audioInitialized || !playbackState.running) return false;
    if (sdPlaybackActive) return true;
    return radioStartup.playing && playbackState.radioRequest == radioStartup.request &&
           selectedStationIndex >= 0 && static_cast<size_t>(selectedStationIndex) < radioStationCount;
}

const char* mainStationName() {
    if (!sdPlaybackActive && visibleStationIndex() == NO_STATION) return "No station or track selected";
    if (mainShowsSd) return trackTitle[0] ? trackTitle : sdPlaybackName;
    if (streamStationName[0]) return streamStationName;
    if (requestedStationIndex < radioStationCount) {
        return radioStations[requestedStationIndex].name;
    }
    return radioStationCount ? "No station selected" : "No radio configured";
}

void formatTrackCredit(char (&credit)[sizeof(artistMarquee.text)]) {
    const char* artist = trackArtist;
    const char* album = sdPlaybackActive ? trackAlbum : "";
    snprintf(credit, sizeof(credit), "%s%s%s", artist, *artist && *album ? " - " : "", album);
}

void drawMainMetadata(uint32_t now, bool force) {
    char artist[sizeof(artistMarquee.text)];
    formatTrackCredit(artist);
    const char* detail = sdNavigationPending() ? "Finding track..." :
        sdPaused ? "Paused" :
        sdPlaybackActive ? "" : radioIsPlaying() && trackTitle[0] ? trackTitle : radioStatus;
    drawMarqueeLine(radioMarquee, mainStationName(), board::amoled ? 45 : 33, now, force);
    drawMarqueeLine(artistMarquee, artist, board::amoled ? 78 : 51, now, force);
    drawMarqueeLine(titleMarquee, detail, board::amoled ? 111 : 69, now, force);
}

void updateMainTextMarquees(uint32_t now) {
    if (currentScreen == SCREEN_MAIN && !volumePanelOpen) drawMainMetadata(now, false);
}

bool playerCanStart() {
    if (!sdPlaybackActive && requestedStationIndex < radioStationCount) return radioPlaybackStopped;
    return !playbackState.running;
}

bool mainPlayerCanStart() {
    return playerCanStart() && (mainShowsSd ? !sdSelectionCleared() : radioStationCount > 0);
}

bool canNavigatePlayback() {
    return sdPlaybackActive ? !sdNavigationPending() : !mainShowsSd && radioStationCount > 1;
}

void navigatePlayback(int direction) {
    if (!canNavigatePlayback()) return;
    if (sdPlaybackActive) {
        requestAdjacentSdTrack(direction);
        return;
    }
    const size_t current = requestedStationIndex < radioStationCount ? requestedStationIndex : 0;
    selectRadio((current + radioStationCount + direction) % radioStationCount);
}

void drawTransportIcon(int index, const lgfx::rgb565_t* icon) {
    markDisplayDirty();
    const int x = TRANSPORT_LEFT + index * TRANSPORT_BUTTON_STRIDE;
    display.pushImage(x + (TRANSPORT_BUTTON_WIDTH - TRANSPORT_ICON_WIDTH) / 2,
                      TRANSPORT_Y + (board::UI_HEIGHT - TRANSPORT_Y - TRANSPORT_ICON_HEIGHT) / 2,
                      TRANSPORT_ICON_WIDTH, TRANSPORT_ICON_HEIGHT, icon);
}

// Compare icon pointers so the idle loop never redraws unchanged buttons.
void updateTransportIcons(bool force = false) {
    if (currentScreen != SCREEN_MAIN) return;
    const bool navigate = canNavigatePlayback();
    const lgfx::rgb565_t* icons[] = {
        navigate ? TRANSPORT_PREVIOUS : TRANSPORT_PREVIOUS_DISABLED,
        sdPlaybackActive && !sdPaused ? TRANSPORT_PAUSE :
            (sdPaused || mainPlayerCanStart()) ? TRANSPORT_PLAY : TRANSPORT_PLAY_DISABLED,
        canStopPlayback() ? TRANSPORT_STOP : TRANSPORT_STOP_DISABLED,
        navigate ? TRANSPORT_NEXT : TRANSPORT_NEXT_DISABLED,
        playbackState.muted ? TRANSPORT_MUTE : TRANSPORT_VOLUME
    };
    static const lgfx::rgb565_t* last[5] = {};
    bool writing = false;
    for (int i = 0; i < 5; ++i) {
        if (!force && last[i] == icons[i]) continue;
        if (!writing) display.startWrite();
        writing = true;
        drawTransportIcon(i, icons[i]);
        last[i] = icons[i];
    }
    if (writing) display.endWrite();
}

void drawTransport() {
    updateTransportIcons(true);
}

void drawVolumeLevel() {
    if (currentScreen != SCREEN_MAIN || !volumePanelOpen) return;
    markDisplayDirty();
    const int level = playbackState.volume;
    const int limit = max(1, static_cast<int>(playbackState.volumeSteps));
    const int knobX = VOLUME_TRACK_LEFT + level * (VOLUME_TRACK_RIGHT - VOLUME_TRACK_LEFT) / limit;
    display.fillRect(12, 57, VOLUME_MUTE_TOUCH_LEFT - 12, 59, TFT_BLACK);
    display.setTextColor(TFT_WHITE, TFT_BLACK);
    display.fillRoundRect(VOLUME_TRACK_LEFT, VOLUME_TRACK_Y - 4,
                          VOLUME_TRACK_RIGHT - VOLUME_TRACK_LEFT + 1, 8, 4, TFT_DARKGREY);
    display.fillRect(VOLUME_TRACK_LEFT, VOLUME_TRACK_Y - 4,
                     knobX - VOLUME_TRACK_LEFT + 1, 8, 0xDE1D);
    display.fillCircle(knobX, VOLUME_TRACK_Y, 12, TFT_WHITE);
    display.pushImage(VOLUME_MUTE_X, VOLUME_MUTE_Y, VOLUME_DIALOG_ICON_WIDTH, VOLUME_DIALOG_ICON_HEIGHT,
                      playbackState.muted ? VOLUME_DIALOG_UNMUTE : VOLUME_DIALOG_MUTE);
    display.fillRect(VOLUME_MUTE_X, 94, VOLUME_DIALOG_ICON_WIDTH, 20, TFT_BLACK);
    display.setTextDatum(middle_center);
    display.drawString(playbackState.muted ? "Unmute" : "Mute",
                       VOLUME_MUTE_X + VOLUME_DIALOG_ICON_WIDTH / 2, 104);
    display.setTextDatum(top_left);
}

void setPlayerMute(bool muted) {
    if (!sdPlaybackActive && audioInitialized) {
        requestRadioMute(muted);
        playbackState.muted = muted;
    } else runPlayerCommand([muted](Audio& audio) { audio.setMute(muted); });
    drawVolumeLevel();
    drawTransport();
}

void updateSdProgress(bool force = false) {
    if (currentScreen != SCREEN_MAIN || volumePanelOpen || !sdPlaybackActive) return;
    const uint32_t duration = sdTrackDuration();
    constexpr int width = MAIN_TEXT_WIDTH - 4;
    const uint64_t elapsed = uint64_t(sdPlaybackOffset) + playbackState.elapsed;
    const int filled = duration ? min(elapsed, uint64_t(duration)) * width / duration : 0;
    static int lastFilled = -1;
    if (!force && filled == lastFilled) return;
    lastFilled = filled;
    markDisplayDirty();
    display.fillRect(MAIN_TEXT_X, AUDIO_BUFFER_BAR_Y, width, 4, TFT_DARKGREY);
    if (filled) display.fillRect(MAIN_TEXT_X, AUDIO_BUFFER_BAR_Y, filled, 4, BROWSER_CORAL);
}

bool canWriteStationFlash() {
    return !playbackState.running && !sdPlaybackActive &&
           (radioPlaybackStopped || requestedStationIndex >= radioStationCount);
}

constexpr char STATION_FLASH_BUSY[] = "Stop playback to save stations or artwork.";

void saveStationVolumesIfDue(uint32_t now);

void setPlayerVolume(uint8_t level) {
    if (level == playbackState.volume) return;
    if (!sdPlaybackActive && audioInitialized) {
        requestRadioVolume(level);
        playbackState.volume = level;
    } else runPlayerCommand([level](Audio& audio) { audio.setVolume(level); });
    if (!sdPlaybackActive && requestedStationIndex < radioStationCount) {
        radioStations[requestedStationIndex].volume = level;
        stationVolumesDirty = true;
        lastStationVolumeChange = millis();
    }
    drawVolumeLevel();
}

void drawMainScreen() {
    markDisplayDirty();

    setScreenMode(SCREEN_MAIN);

    // Conserver la barre superieure
    display.fillRect(
        0, CONTENT_Y, board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y, TFT_BLACK
    );
    codecBadgeDirty = true;

    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);

    display.setTextColor(TFT_WHITE, TFT_BLACK);

    if (volumePanelOpen) {
        display.drawRoundRect(8, 35, 304, 84, 8, BROWSER_BORDER);
        display.drawString("Volume", VOLUME_TRACK_LEFT, 41);
        drawVolumeLevel();
    } else {
        drawMainMetadata(millis(), true);
        display.fillRoundRect(MAIN_ICON_X, MAIN_ICON_Y, MAIN_ICON_SIZE, MAIN_ICON_SIZE,
                              8, BROWSER_PANEL);
        display.drawRoundRect(MAIN_ICON_X, MAIN_ICON_Y, MAIN_ICON_SIZE, MAIN_ICON_SIZE,
                              8, BROWSER_BORDER);
        if (sdPlaybackActive || visibleStationIndex() != NO_STATION) {
            const RadioStation* station = sdPlaybackActive ? nullptr : &radioStations[requestedStationIndex];
            char initials[3];
            getStationInitials(station ? station->name : sdPlaybackName, initials);
            drawPlaybackArtwork(station, initials);
        } else {
            // Empty artwork uses the same music-note placeholder as the web player.
            constexpr int unit = MAIN_ICON_SIZE / 10;
            constexpr int stem = MAIN_ICON_X + 6 * unit;
            constexpr int top = MAIN_ICON_Y + 2 * unit;
            display.fillRect(stem, top, unit / 2, 5 * unit, BROWSER_CORAL);
            display.fillRect(stem, top, 2 * unit, unit, BROWSER_CORAL);
            display.fillCircle(stem - unit / 2, top + 5 * unit, unit, BROWSER_CORAL);
        }
        drawAudioInfo();
        updateSdProgress(true);
    }
    drawTransport();
}

// ==========================================
// RADIO MENU
// ==========================================
void getStationInitials(const char* name, char initials[3]) {
    initials[0] = name[0] ? name[0] : '?';
    initials[1] = '\0';
    initials[2] = '\0';

    const char* nextWord = strchr(name, ' ');
    if (nextWord) {
        while (*nextWord == ' ') ++nextWord;
        if (*nextWord && *nextWord != '[') {
            initials[1] = *nextWord;
            initials[2] = '\0';
        }
    } else if (name[1]) {
        initials[1] = name[1];
        initials[2] = '\0';
    }

    for (size_t i = 0; initials[i]; ++i) {
        if (initials[i] >= 'a' && initials[i] <= 'z') {
            initials[i] -= 'a' - 'A';
        }
    }
}

void initRadioIconCache() {
    radioIconCacheReady =
        LittleFS.begin(true, "/littlefs", 10, "radio_icons");
    if (radioIconCacheReady) {
        recordSerialDiagnostic("[Icons] Cache ready: %lu bytes available\n",
                      static_cast<unsigned long>(
                          LittleFS.totalBytes() - LittleFS.usedBytes()));
    } else {
        recordSerialDiagnostic("[Icons] Cache filesystem initialization failed");
    }
}

void makeStationIconPath(uint32_t stationId, const char* extension,
                         char* path, size_t pathSize) {
    snprintf(path, pathSize, "/radio_%lu.%s",
             static_cast<unsigned long>(stationId), extension);
}

int findStationIndex(uint32_t stationId) {
    for (size_t i = 0; i < radioStationCount; ++i) {
        if (radioStations[i].id == stationId) return static_cast<int>(i);
    }
    return -1;
}

bool findStationIconPath(uint32_t stationId, char* path, size_t pathSize) {
    const int index = findStationIndex(stationId);
    if (index < 0 || !radioStations[index].iconExtension) return false;
    makeStationIconPath(stationId, radioStations[index].iconExtension, path, pathSize);
    return true;
}

uint32_t nextRadioRevision() {
    static uint32_t version = esp_random();
    if (++version == 0) ++version;
    return version;
}

void indexStationIcons() {
    stationListVersion = nextRadioRevision();
    if (!radioIconCacheReady) return;
    File directory = LittleFS.open("/");
    if (!directory) return;
    for (String path = directory.getNextFileName(); path.length(); path = directory.getNextFileName()) {
        if (!path.startsWith("/radio_")) continue;
        char* suffix;
        const char* digits = path.c_str() + 7;
        const uint32_t id = strtoul(digits, &suffix, 10);
        const int index = findStationIndex(id);
        if (index < 0 || suffix == digits) continue;
        auto& station = radioStations[index];
        if (strcmp(suffix, ".jpg") == 0) station.iconExtension = "jpg";
        else if (!station.iconExtension && strcmp(suffix, ".png") == 0) station.iconExtension = "png";
        else continue;
        station.iconVersion = nextRadioRevision();
    }
}

bool isValidStreamUrl(const char* url) {
    if (!url) return false;
    if (strncmp(url, "http://", 7) == 0) return url[7] != '\0';
    if (strncmp(url, "https://", 8) == 0) return url[8] != '\0';
    return false;
}

bool stationExistsIn(const RadioStation* stations, size_t count,
                     uint32_t stationId) {
    for (size_t i = 0; i < count; ++i) {
        if (stations[i].id == stationId) return true;
    }
    return false;
}

StationList allocateStations(size_t count) {
    return StationList(count ? new (std::nothrow) RadioStation[count] : nullptr);
}

void copyStation(RadioStation& station, uint32_t id, const char* name,
                 const char* url) {
    station.id = id;
    strlcpy(station.name, name, sizeof(station.name));
    strlcpy(station.url, url, sizeof(station.url));
    station.volume = DEFAULT_STATION_VOLUME;
}

constexpr size_t DEFAULT_RADIO_STATION_COUNT =
    sizeof(DEFAULT_RADIO_STATIONS) / sizeof(DEFAULT_RADIO_STATIONS[0]);

StationList createDefaultRadioStations() {
    StationList defaults = allocateStations(DEFAULT_RADIO_STATION_COUNT);
    if (!defaults) return nullptr;
    for (size_t i = 0; i < DEFAULT_RADIO_STATION_COUNT; ++i) {
        const auto& station = DEFAULT_RADIO_STATIONS[i];
        copyStation(defaults[i], station.id, station.name, station.url);
    }
    return defaults;
}

void loadDefaultRadioStations() {
    StationList defaults = createDefaultRadioStations();
    if (!defaults) {
        recordSerialDiagnostic("[Radio] Could not allocate default station list");
        return;
    }
    radioStations = std::move(defaults);
    radioStationCount = DEFAULT_RADIO_STATION_COUNT;
    nextRadioStationId = 6;
}

bool persistRadioStations(const RadioStation* stations, size_t count) {
    JsonDocument document;
    JsonArray array = document["stations"].to<JsonArray>();
    for (size_t i = 0; i < count; ++i) {
        JsonObject station = array.add<JsonObject>();
        station["id"] = stations[i].id;
        station["name"] = stations[i].name;
        station["url"] = stations[i].url;
        station["volume"] = stations[i].volume;
    }

    if (document.overflowed()) return false;
    const size_t expectedSize = measureJson(document);
    File file = LittleFS.open("/stations.tmp", "w");
    if (!file) return false;
    const size_t written = serializeJson(document, file);
    file.flush();
    file.close();
    file = LittleFS.open("/stations.tmp", "r");
    bool verified = written == expectedSize && file &&
                    file.size() == expectedSize && !deserializeJson(document, file);
    file.close();
    const JsonArrayConst saved = document["stations"].as<JsonArrayConst>();
    verified = verified && !saved.isNull() && saved.size() == count;
    for (size_t i = 0; verified && i < count; ++i) {
        const JsonObjectConst station = saved[i].as<JsonObjectConst>();
        verified = (station["id"] | 0U) == stations[i].id &&
                   strcmp(station["name"] | "", stations[i].name) == 0 &&
                   strcmp(station["url"] | "", stations[i].url) == 0 &&
                   (station["volume"] | DEFAULT_STATION_VOLUME) ==
                       stations[i].volume;
    }
    // LittleFS atomically replaces the destination on the same filesystem.
    if (!verified || !LittleFS.rename("/stations.tmp", "/stations.json")) {
        LittleFS.remove("/stations.tmp");
        return false;
    }
    if (LittleFS.exists("/stations.bak")) LittleFS.remove("/stations.bak");
    return true;
}

void saveStationVolumesIfDue(uint32_t now) {
    if (!stationVolumesDirty || !canWriteStationFlash() ||
        now - lastStationVolumeChange < STATION_VOLUME_SAVE_DELAY_MS) {
        return;
    }
    if (persistRadioStations(radioStations.get(), radioStationCount)) {
        stationVolumesDirty = false;
    } else {
        recordSerialDiagnostic("[Radio] Failed to save station volume settings");
        lastStationVolumeChange = now;
    }
}

bool readImageSignature(const uint8_t* signature, size_t length, bool& isJpeg) {
    constexpr uint8_t pngSignature[] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    isJpeg = length >= 3 && signature[0] == 0xff &&
        signature[1] == 0xd8 && signature[2] == 0xff;
    return isJpeg || (length >= sizeof(pngSignature) &&
                      memcmp(signature, pngSignature, sizeof(pngSignature)) == 0);
}

bool readImageSignature(const char* path, bool& isJpeg, bool& isPng) {
    uint8_t signature[8];
    File file = LittleFS.open(path, "r");
    if (!file) return false;
    const size_t length = file.read(signature, sizeof(signature));
    const bool valid = readImageSignature(signature, length, isJpeg);
    isPng = valid && !isJpeg;
    return valid;
}

bool readSdBytes(File& file, uint32_t offset, uint8_t* data, size_t length) {
    return file.seek(offset) && file.read(data, length) == length;
}

uint32_t readBigEndian32(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24) |
           (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) |
           static_cast<uint32_t>(data[3]);
}

bool readSynchsafe32(const uint8_t* data, uint32_t& value) {
    if ((data[0] | data[1] | data[2] | data[3]) & 0x80) return false;
    value = (static_cast<uint32_t>(data[0]) << 21) |
            (static_cast<uint32_t>(data[1]) << 14) |
            (static_cast<uint32_t>(data[2]) << 7) |
            static_cast<uint32_t>(data[3]);
    return true;
}

bool findId3PictureData(File& file, uint32_t bodyOffset, uint32_t bodySize,
                        bool id3v22, uint32_t& imageOffset,
                        uint32_t& imageSize) {
    const uint64_t frameEnd = static_cast<uint64_t>(bodyOffset) + bodySize;
    if (frameEnd > file.size() || !file.seek(bodyOffset)) return false;

    uint8_t encoding = 0;
    if (file.read(&encoding, 1) != 1 || encoding > 3) return false;
    if (id3v22) {
        uint8_t imageFormat[3];
        if (file.read(imageFormat, sizeof(imageFormat)) != sizeof(imageFormat)) {
            return false;
        }
    } else {
        bool mimeTerminated = false;
        for (size_t i = 0; i < 128 && file.position() < frameEnd; ++i) {
            uint8_t character = 0;
            if (file.read(&character, 1) != 1) return false;
            if (character == 0) {
                mimeTerminated = true;
                break;
            }
        }
        if (!mimeTerminated) return false;
    }

    uint8_t pictureType = 0;
    if (file.read(&pictureType, 1) != 1) return false;
    (void)pictureType;

    bool descriptionTerminated = false;
    if (encoding == 1 || encoding == 2) {
        while (file.position() + 1 < frameEnd) {
            uint8_t terminator[2];
            if (file.read(terminator, sizeof(terminator)) != sizeof(terminator)) {
                return false;
            }
            if (terminator[0] == 0 && terminator[1] == 0) {
                descriptionTerminated = true;
                break;
            }
        }
    } else {
        while (file.position() < frameEnd) {
            uint8_t terminator = 0;
            if (file.read(&terminator, 1) != 1) return false;
            if (terminator == 0) {
                descriptionTerminated = true;
                break;
            }
        }
    }
    if (!descriptionTerminated || file.position() >= frameEnd) return false;

    const uint32_t start = static_cast<uint32_t>(file.position());
    const uint32_t length = static_cast<uint32_t>(frameEnd - start);
    if (length < 8 || length > MAX_RADIO_ICON_BYTES) return false;
    uint8_t signature[8];
    if (!readSdBytes(file, start, signature, sizeof(signature))) return false;
    const bool isJpeg = signature[0] == 0xff && signature[1] == 0xd8 &&
                        signature[2] == 0xff;
    const bool isPng = signature[0] == 0x89 && signature[1] == 'P' &&
                       signature[2] == 'N' && signature[3] == 'G' &&
                       signature[4] == 0x0d && signature[5] == 0x0a &&
                       signature[6] == 0x1a && signature[7] == 0x0a;
    if (!isJpeg && !isPng) return false;

    imageOffset = start;
    imageSize = length;
    return true;
}

template <typename Visitor>
bool visitId3Frames(File& file, uint32_t start, uint32_t end, Visitor visit) {
    uint8_t header[10];
    if (end - start < sizeof(header) ||
        !readSdBytes(file, start, header, sizeof(header)) ||
        memcmp(header, "ID3", 3) != 0 ||
        header[3] < 2 || header[3] > 4 ||
        (header[5] & 0x80) != 0) {
        return false;
    }

    uint32_t tagSize = 0;
    if (!readSynchsafe32(header + 6, tagSize)) return false;
    const uint64_t tagEnd = uint64_t(start) + sizeof(header) + tagSize;
    if (tagEnd > end) return false;
    const bool id3v22 = header[3] == 2;
    uint32_t position = start + sizeof(header);

    if ((header[5] & 0x40) != 0) {
        uint8_t extendedSize[4];
        if (id3v22 ||
            !readSdBytes(file, position, extendedSize, sizeof(extendedSize))) {
            return false;
        }
        uint32_t size = 0;
        if (header[3] == 3) {
            size = readBigEndian32(extendedSize) + sizeof(extendedSize);
        } else if (!readSynchsafe32(extendedSize, size)) {
            return false;
        }
        if (size < sizeof(extendedSize) || size > tagEnd - position) return false;
        position += size;
    }

    while (position < tagEnd) {
        uint8_t frameHeader[10] = {};
        const uint32_t frameHeaderSize = id3v22 ? 6 : sizeof(frameHeader);
        if (tagEnd - position < frameHeaderSize ||
            !readSdBytes(file, position, frameHeader, frameHeaderSize)) {
            return false;
        }

        const bool emptyFrame = id3v22
            ? frameHeader[0] == 0 && frameHeader[1] == 0 && frameHeader[2] == 0
            : frameHeader[0] == 0 && frameHeader[1] == 0 &&
              frameHeader[2] == 0 && frameHeader[3] == 0;
        if (emptyFrame) return false;

        uint32_t frameSize = 0;
        if (id3v22) {
            frameSize = (static_cast<uint32_t>(frameHeader[3]) << 16) |
                        (static_cast<uint32_t>(frameHeader[4]) << 8) |
                        static_cast<uint32_t>(frameHeader[5]);
        } else {
            if (header[3] == 4) {
                if (!readSynchsafe32(frameHeader + 4, frameSize)) return false;
            } else {
                frameSize = readBigEndian32(frameHeader + 4);
            }
        }
        const uint64_t bodyOffset = static_cast<uint64_t>(position) +
                                    frameHeaderSize;
        if (frameSize == 0 || bodyOffset + frameSize > tagEnd) return false;
        if (visit(frameHeader, id3v22, static_cast<uint32_t>(bodyOffset), frameSize)) return true;
        position = static_cast<uint32_t>(bodyOffset + frameSize);
    }
    return false;
}

bool findId3Artwork(File& file, uint32_t start, uint32_t end,
                   uint32_t& imageOffset, uint32_t& imageSize) {
    return visitId3Frames(file, start, end,
        [&](const uint8_t* frame, bool v22, uint32_t offset, uint32_t size) {
            const bool picture = v22 ? memcmp(frame, "PIC", 3) == 0
                                    : memcmp(frame, "APIC", 4) == 0 && frame[9] == 0;
            return picture && findId3PictureData(file, offset, size, v22, imageOffset, imageSize);
        });
}


uint32_t readLittleEndian32(const uint8_t* data) {
    return uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
           (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
}

SdPcmFormat readFlacPcmFormat(const char* path) {
    File file = SD.open(path, FILE_READ);
    // The first metadata block is STREAMINFO. Its packed audio fields start
    // ten bytes into the block payload.
    uint8_t header[26];
    if (!file || !readSdBytes(file, 0, header, sizeof(header))) return {};
    if (memcmp(header, "ID3", 3) == 0) {
        uint32_t tagSize;
        if (!readSynchsafe32(header + 6, tagSize) ||
            !readSdBytes(file, 10 + tagSize, header, sizeof(header))) return {};
    }
    if (memcmp(header, "fLaC", 4) != 0 || (readBigEndian32(header + 4) & 0x7fffffff) != 34) {
        return {};
    }
    const uint32_t fields = readBigEndian32(header + 18);
    const uint32_t sampleRate = fields >> 12;
    const unsigned channels = ((fields >> 9) & 7) + 1;
    const uint8_t bitDepth = ((fields >> 4) & 31) + 1;
    const uint64_t samples = (uint64_t(fields & 15) << 32) | readBigEndian32(header + 22);
    if (samples) {
        // Count decoded PCM in 32-bit words, matching the ALAC adapter.
        recordSerialDiagnostic("[FLAC] %lu Hz %u-bit, %u ch, %llu PCM bytes\n",
                      static_cast<unsigned long>(sampleRate), unsigned(bitDepth), channels,
                      static_cast<unsigned long long>(samples * channels * sizeof(int32_t)));
    } else {
        recordSerialDiagnostic("[FLAC] %lu Hz %u-bit, %u ch, PCM byte count unavailable\n",
                      static_cast<unsigned long>(sampleRate), unsigned(bitDepth), channels);
    }
    return {sampleRate, bitDepth};
}

bool findFlacArtwork(File& file, uint32_t end, uint32_t& offset, uint32_t& size) {
    uint32_t pos = 4;
    while (end - pos >= 4) {
        uint8_t block[4];
        if (!readSdBytes(file, pos, block, sizeof(block))) break;
        pos += 4;
        const uint32_t length = readBigEndian32(block) & 0xffffff;
        if (length > end - pos) break;
        const uint32_t limit = pos + length;
        if ((block[0] & 0x7f) == 6 && length >= 32) {
            uint8_t field[4];
            uint32_t cursor = pos + 4;
            // Skip the length-prefixed MIME type and description.
            for (int i = 0; i < 2 && limit - cursor >= 4; ++i) {
                if (!readSdBytes(file, cursor, field, sizeof(field))) break;
                const uint32_t bytes = readBigEndian32(field);
                cursor += 4;
                if (bytes > limit - cursor) break;
                cursor += bytes;
                if (i == 1 && limit - cursor >= 20 &&
                    readSdBytes(file, cursor + 16, field, sizeof(field))) {
                    const uint32_t bytesOfImage = readBigEndian32(field);
                    if (bytesOfImage >= 8 && bytesOfImage <= MAX_RADIO_ICON_BYTES &&
                        bytesOfImage == limit - cursor - 20) {
                        offset = cursor + 20;
                        size = bytesOfImage;
                        return true;
                    }
                }
            }
        }
        if (block[0] & 0x80) break;
        pos = limit;
    }
    return false;
}

bool findMp4Metadata(File& file, uint32_t start, uint32_t end, unsigned depth,
                     const char* item, uint32_t& offset, uint32_t& size) {
    if (depth > 5) return false;
    while (end - start >= 8) {
        uint8_t header[16];
        if (!readSdBytes(file, start, header, 8)) return false;
        uint32_t length = readBigEndian32(header);
        uint32_t headerSize = 8;
        if (length == 1) {
            if (end - start < 16 || !readSdBytes(file, start + 8, header + 8, 8) ||
                readBigEndian32(header + 8) != 0) return false;
            length = readBigEndian32(header + 12);
            headerSize = 16;
        } else if (length == 0) {
            length = end - start;
        }
        if (length < headerSize || length > end - start) return false;
        const uint32_t limit = start + length;
        uint32_t body = start + headerSize;
        const uint8_t* type = header + 4;
        if (depth == 5 && memcmp(type, "data", 4) == 0 && limit - body > 8 &&
            limit - body - 8 <= MAX_RADIO_ICON_BYTES) {
            offset = body + 8;
            size = limit - offset;
            return true;
        }
        const char* containers[] = {"moov", "udta", "meta", "ilst", item};
        if (depth < 5 && memcmp(type, containers[depth], 4) == 0) {
            if (depth == 2 && limit - body >= 4) body += 4; // FullBox header
            if (findMp4Metadata(file, body, limit, depth + 1, item, offset, size)) return true;
        }
        start = limit;
    }
    return false;
}

void readMp4TrackText(File& file, uint32_t end, const char* item, char* text, size_t capacity) {
    uint32_t offset;
    uint32_t size;
    if (!findMp4Metadata(file, 0, end, 0, item, offset, size)) return;
    uint8_t type[4];
    if (!readSdBytes(file, offset - 8, type, sizeof(type)) || readBigEndian32(type) != 1) return;
    const size_t length = min(static_cast<size_t>(size), capacity - 1);
    if (readSdBytes(file, offset, reinterpret_cast<uint8_t*>(text), length)) text[length] = '\0';
    else text[0] = '\0';
}

bool cacheSdArtwork(File& source, uint32_t imageOffset, uint32_t imageSize,
                    const uint8_t* image = nullptr) {
    if (!imageSize || imageSize > MAX_RADIO_ICON_BYTES) return false;

    std::unique_ptr<uint8_t, decltype(&free)> data(
        static_cast<uint8_t*>(ps_malloc(imageSize)), &free);
    if (!data) return false;
    if (image) {
        memcpy(data.get(), image, imageSize);
    } else if (!readSdBytes(source, imageOffset, data.get(), imageSize)) {
        return false;
    }

    bool isJpeg = false;
    if (!readImageSignature(data.get(), imageSize, isJpeg)) return false;
    sdArtwork = std::move(data);
    sdArtworkSize = imageSize;
    sdArtworkIsJpeg = isJpeg;
    ++sdArtworkVersion;
    if (sdArtworkVersion == 0) ++sdArtworkVersion;
    return true;
}

bool saveOggCommentArtwork(File& file, const uint8_t* packet, uint32_t size) {
    uint32_t pos;
    if (size >= 8 && memcmp(packet, "OpusTags", 8) == 0) {
        pos = 8;
    } else if (size >= 7 && memcmp(packet, "\x03vorbis", 7) == 0) {
        pos = 7;
    } else {
        return false;
    }
    if (size - pos < 4) return false;
    const uint32_t vendorSize = readLittleEndian32(packet + pos);
    pos += 4;
    if (vendorSize > size - pos || size - pos - vendorSize < 4) return false;
    pos += vendorSize;
    const uint32_t comments = readLittleEndian32(packet + pos);
    pos += 4;
    for (uint32_t i = 0; i < comments && size - pos >= 4; ++i) {
        const uint32_t length = readLittleEndian32(packet + pos);
        pos += 4;
        if (length > size - pos) return false;
        const uint8_t* comment = packet + pos;
        pos += length;
        constexpr char pictureKey[] = "METADATA_BLOCK_PICTURE=";
        constexpr char coverKey[] = "COVERART=";
        const bool picture = length > sizeof(pictureKey) - 1 &&
            strncasecmp(reinterpret_cast<const char*>(comment), pictureKey, sizeof(pictureKey) - 1) == 0;
        const bool cover = length > sizeof(coverKey) - 1 &&
            strncasecmp(reinterpret_cast<const char*>(comment), coverKey, sizeof(coverKey) - 1) == 0;
        if (!picture && !cover) continue;
        const size_t keyLength = picture ? sizeof(pictureKey) - 1 : sizeof(coverKey) - 1;
        const size_t encodedLength = length - keyLength;
        if (encodedLength > 4 * ((MAX_RADIO_ICON_BYTES + 4096 + 2) / 3)) continue;
        const size_t capacity = (encodedLength / 4 + 1) * 3;
        std::unique_ptr<uint8_t, decltype(&free)> decoded(
            static_cast<uint8_t*>(ps_malloc(capacity)), &free);
        size_t decodedSize = 0;
        if (!decoded || mbedtls_base64_decode(decoded.get(), capacity, &decodedSize,
                                             comment + keyLength, encodedLength) != 0) continue;
        size_t imageStart = 0;
        if (picture) {
            imageStart = 4; // Picture type
            if (decodedSize < 32) continue;
            for (int field = 0; field < 2; ++field) {
                if (decodedSize - imageStart < 4) break;
                const uint32_t fieldSize = readBigEndian32(decoded.get() + imageStart);
                imageStart += 4;
                if (fieldSize > decodedSize - imageStart) break;
                imageStart += fieldSize;
                if (field == 1 && decodedSize - imageStart >= 20) {
                    imageStart += 20; // Dimensions, color information, and image length
                    if (readBigEndian32(decoded.get() + imageStart - 4) == decodedSize - imageStart &&
                        cacheSdArtwork(file, 0, decodedSize - imageStart, decoded.get() + imageStart)) {
                        return true;
                    }
                }
            }
        } else if (cacheSdArtwork(file, 0, decodedSize, decoded.get())) {
            return true;
        }
    }
    return false;
}

template <typename Visitor>
bool visitOggComments(File& file, uint32_t end, uint32_t maxPacket, Visitor visit) {
    // Vorbis and Opus put the comment packet immediately after identification.
    std::unique_ptr<uint8_t, decltype(&free)> packet(nullptr, &free);
    uint32_t pos = 0, packetSize = 0, serial = 0;
    bool firstPacket = true;
    while (end - pos >= 27) {
        uint8_t header[27], segments[255];
        if (!readSdBytes(file, pos, header, sizeof(header)) || memcmp(header, "OggS", 4) != 0) return false;
        const uint32_t pageSerial = readLittleEndian32(header + 14);
        if (pos == 0) serial = pageSerial;
        pos += sizeof(header);
        const unsigned count = header[26];
        if (count > end - pos || !readSdBytes(file, pos, segments, count)) return false;
        pos += count;
        for (unsigned i = 0; i < count; ++i) {
            const uint32_t length = segments[i];
            if (length > end - pos) return false;
            if (pageSerial == serial) {
                if (!firstPacket && length) {
                    if (!packet) packet.reset(static_cast<uint8_t*>(ps_malloc(maxPacket)));
                    if (!packet || length > maxPacket - packetSize ||
                        !readSdBytes(file, pos, packet.get() + packetSize, length)) return false;
                    packetSize += length;
                }
                if (length < 255) {
                    if (!firstPacket) return packet && visit(packet.get(), packetSize);
                    firstPacket = false;
                }
            }
            pos += length;
        }
    }
    return false;
}

bool findOggArtwork(File& file, uint32_t end) {
    constexpr uint32_t maxPacket = 4 * ((MAX_RADIO_ICON_BYTES + 4096 + 2) / 3) + 32768;
    return visitOggComments(file, end, maxPacket, [&](const uint8_t* packet, uint32_t size) {
        return saveOggCommentArtwork(file, packet, size);
    });
}

bool findWaveArtwork(File& file, uint32_t end, uint32_t& offset, uint32_t& size) {
    uint32_t pos = 12;
    while (end - pos >= 8) {
        uint8_t chunk[8];
        if (!readSdBytes(file, pos, chunk, sizeof(chunk))) return false;
        pos += sizeof(chunk);
        const uint32_t length = readLittleEndian32(chunk + 4);
        if (length > end - pos) return false;
        if ((memcmp(chunk, "ID3 ", 4) == 0 || memcmp(chunk, "id3 ", 4) == 0) &&
            findId3Artwork(file, pos, pos + length, offset, size)) return true;
        pos += length;
        if ((length & 1) && pos < end) ++pos;
    }
    return false;
}

bool readCafText(File& file, uint32_t end, char* text, size_t capacity) {
    size_t length = 0;
    while (file.position() < end) {
        const int c = file.read();
        if (c < 0) break;
        if (!c) {
            text[length] = '\0';
            return true;
        }
        if (length + 1 < capacity) text[length++] = static_cast<char>(c);
    }
    return false;
}

void readCafTrackTags(File& file, uint32_t end, char* title, size_t titleSize,
                      char* artist, size_t artistSize, char* album, size_t albumSize) {
    uint32_t pos = 8;
    while (end - pos >= 12) {
        uint8_t chunk[12];
        if (!readSdBytes(file, pos, chunk, sizeof(chunk))) return;
        pos += sizeof(chunk);
        const uint32_t size = readBigEndian32(chunk + 8);
        if (readBigEndian32(chunk + 4) || size > end - pos) return;
        const uint32_t limit = pos + size;
        if (memcmp(chunk, "info", 4) == 0 && size >= 4) {
            uint8_t count[4];
            if (file.read(count, sizeof(count)) != sizeof(count)) return;
            const uint32_t entries = readBigEndian32(count);
            for (uint32_t i = 0; i < entries; ++i) {
                char key[16];
                char value[sizeof(trackAlbum)];
                if (!readCafText(file, limit, key, sizeof(key)) ||
                    !readCafText(file, limit, value, sizeof(value))) return;
                if (album && strcasecmp(key, "album") == 0) strlcpy(album, value, albumSize);
                else if (strcasecmp(key, "artist") == 0 || strcasecmp(key, "author") == 0) {
                    strlcpy(artist, value, artistSize);
                } else if (strcasecmp(key, "title") == 0) {
                    strlcpy(title, value, titleSize);
                }
            }
            return;
        }
        pos = limit;
    }
}

bool prepareSdArtwork(const char* path) {
    File audioFile = SD.open(path, FILE_READ);
    if (!audioFile || audioFile.size() > UINT32_MAX) return false;
    const uint32_t end = audioFile.size();
    uint8_t header[12];
    if (!readSdBytes(audioFile, 0, header, sizeof(header))) return false;
    const bool mp4 = memcmp(header + 4, "ftyp", 4) == 0;
    if (mp4 && sdAlacPlayback) {
        // The ALAC adapter supplies PCM to Audio, so it cannot emit the MP4 tags.
        readMp4TrackText(audioFile, end, "\xA9nam", trackTitle, sizeof(trackTitle));
        readMp4TrackText(audioFile, end, "\xA9" "ART", trackArtist, sizeof(trackArtist));
        if (!trackArtist[0])
            readMp4TrackText(audioFile, end, "\xA9" "art", trackArtist, sizeof(trackArtist));
        readMp4TrackText(audioFile, end, "\xA9" "alb", trackAlbum, sizeof(trackAlbum));
    } else if (sdAlacPlayback && memcmp(header, "caff", 4) == 0) {
        readCafTrackTags(audioFile, end, trackTitle, sizeof(trackTitle),
                         trackArtist, sizeof(trackArtist), trackAlbum, sizeof(trackAlbum));
    }
    uint32_t imageOffset = 0;
    uint32_t imageSize = 0;
    bool found = false;
    if (memcmp(header, "OggS", 4) == 0) {
        if (findOggArtwork(audioFile, end)) return true;
    } else if (memcmp(header, "ID3", 3) == 0) {
        found = findId3Artwork(audioFile, 0, end, imageOffset, imageSize);
    } else if (memcmp(header, "fLaC", 4) == 0) {
        found = findFlacArtwork(audioFile, end, imageOffset, imageSize);
    } else if (memcmp(header, "RIFF", 4) == 0 && memcmp(header + 8, "WAVE", 4) == 0) {
        found = findWaveArtwork(audioFile, end, imageOffset, imageSize);
    } else if (mp4) {
        found = findMp4Metadata(audioFile, 0, end, 0, "covr", imageOffset, imageSize);
    }
    if (found && cacheSdArtwork(audioFile, imageOffset, imageSize)) return true;
    audioFile.close();

    // A same-name cover also works for containers without an embedded cover tag.
    String base(path);
    const int extension = base.lastIndexOf('.');
    if (extension <= base.lastIndexOf('/')) return false;
    base.remove(extension);
    for (const char* suffix : {".jpg", ".jpeg", ".png"}) {
        File cover = SD.open(base + suffix, FILE_READ);
        if (cover && cover.size() <= MAX_RADIO_ICON_BYTES &&
            cacheSdArtwork(cover, 0, cover.size())) return true;
    }
    return false;
}

bool loadStationFile(const char* path) {
    if (!LittleFS.exists(path)) return false;
    File file = LittleFS.open(path, "r");
    if (!file) return false;
    JsonDocument document;
    const DeserializationError error = deserializeJson(document, file);
    file.close();
    JsonArrayConst array = document["stations"].as<JsonArrayConst>();
    if (error || array.isNull() || array.size() > MAX_RADIO_STATIONS) {
        return false;
    }

    StationList loaded = allocateStations(array.size());
    if (array.size() && !loaded) return false;
    size_t count = 0;
    uint32_t greatestId = 0;
    for (JsonObjectConst item : array) {
        const uint32_t id = item["id"] | 0U;
        const char* name = item["name"] | "";
        const char* url = item["url"] | "";
        if (id == 0 || !name[0] || strlen(name) >= sizeof(RadioStation::name) ||
            !isValidStreamUrl(url) ||
            strlen(url) >= sizeof(RadioStation::url) ||
            stationExistsIn(loaded.get(), count, id)) {
            return false;
        }
        copyStation(loaded[count], id, name, url);
        const uint8_t volume = item["volume"] | DEFAULT_STATION_VOLUME;
        if (volume > MAX_STATION_VOLUME) return false;
        loaded[count].volume = volume;
        greatestId = max(greatestId, id);
        ++count;
    }

    radioStations = std::move(loaded);
    radioStationCount = count;
    nextRadioStationId = greatestId + 1;
    if (nextRadioStationId == 0) nextRadioStationId = 1;
    recordSerialDiagnostic("[Web] Loaded %u stations from %s\n",
                  static_cast<unsigned>(radioStationCount), path);
    return true;
}

void loadRadioStations() {
    if (radioIconCacheReady &&
        (loadStationFile("/stations.json") || loadStationFile("/stations.bak"))) {
        return;
    }
    loadDefaultRadioStations();
}

void sendJsonError(int statusCode, const char* message) {
    JsonDocument document;
    document["error"] = message;
    String response;
    serializeJson(document, response);
    radioWebServer.send(statusCode, "application/json", response);
}

FirmwareUpdateSnapshot getFirmwareUpdateSnapshot() {
    FirmwareUpdateSnapshot snapshot;
    portENTER_CRITICAL(&firmwareUpdateMux);
    snapshot = firmwareUpdate;
    portEXIT_CRITICAL(&firmwareUpdateMux);
    return snapshot;
}

bool rejectDuringFirmwareInstall() {
    if (getFirmwareUpdateSnapshot().state != FirmwareUpdateState::Installing) {
        return false;
    }
    sendJsonError(409, "This action is unavailable during firmware installation");
    return true;
}

void setFirmwareUpdateStatus(FirmwareUpdateState state, const char* message) {
    portENTER_CRITICAL(&firmwareUpdateMux);
    firmwareUpdate.state = state;
    snprintf(firmwareUpdate.message, sizeof(firmwareUpdate.message), "%s",
             message);
    portEXIT_CRITICAL(&firmwareUpdateMux);
}

void setFirmwareUpdateResult(FirmwareUpdateState state, const char* version,
                             const char* releaseDate, const char* assetUrl,
                             const char* message) {
    portENTER_CRITICAL(&firmwareUpdateMux);
    firmwareUpdate.state = state;
    snprintf(firmwareUpdate.latestVersion, sizeof(firmwareUpdate.latestVersion),
             "%s", version ? version : "");
    snprintf(firmwareUpdate.latestReleaseDate,
             sizeof(firmwareUpdate.latestReleaseDate), "%s",
             releaseDate ? releaseDate : "");
    snprintf(firmwareUpdate.message, sizeof(firmwareUpdate.message), "%s",
             message);
    snprintf(firmwareAssetUrl, sizeof(firmwareAssetUrl), "%s",
             assetUrl ? assetUrl : "");
    portEXIT_CRITICAL(&firmwareUpdateMux);
}

bool parseFirmwareVersion(const char* version, uint32_t components[3]) {
    if (!version || !*version) return false;
    if (*version == 'v') ++version;

    for (size_t component = 0; component < 3; ++component) {
        if (*version < '0' || *version > '9') return false;
        uint32_t value = 0;
        do {
            const uint32_t digit = static_cast<uint32_t>(*version - '0');
            if (value > (UINT32_MAX - digit) / 10) return false;
            value = value * 10 + digit;
            ++version;
        } while (*version >= '0' && *version <= '9');
        components[component] = value;
        if (component < 2) {
            if (*version != '.') return false;
            ++version;
        }
    }
    return *version == '\0';
}

bool isFirmwareVersionNewer(const char* candidate, const char* current) {
    uint32_t candidateParts[3];
    uint32_t currentParts[3];
    if (!parseFirmwareVersion(candidate, candidateParts) ||
        !parseFirmwareVersion(current, currentParts)) {
        return false;
    }
    for (size_t i = 0; i < 3; ++i) {
        if (candidateParts[i] != currentParts[i]) {
            return candidateParts[i] > currentParts[i];
        }
    }
    return false;
}

bool getLatestFirmwareRelease(char* version, size_t versionCapacity,
                              char* releaseDate, size_t releaseDateCapacity,
                              char* assetUrl, size_t assetUrlCapacity,
                              char* error, size_t errorCapacity) {
    WiFiClientSecure secureClient;
    secureClient.useBuiltinCACertBundle();

    HTTPClient http;
    http.setConnectTimeout(15000);
    http.setTimeout(20000);
    if (!http.begin(secureClient, LATEST_RELEASE_API)) {
        snprintf(error, errorCapacity, "Could not start GitHub release request");
        return false;
    }
    http.addHeader("Accept", "application/vnd.github+json");
    http.addHeader("User-Agent", "ESP32-Web-Radio");

    const int statusCode = http.GET();
    if (statusCode != HTTP_CODE_OK) {
        if (statusCode < 0) {
            const String reason = http.errorToString(statusCode);
            snprintf(error, errorCapacity, "GitHub check failed: %s",
                     reason.c_str());
        } else {
            snprintf(error, errorCapacity, "GitHub returned HTTP %d",
                     statusCode);
        }
        http.end();
        return false;
    }

    JsonDocument filter;
    filter["tag_name"] = true;
    filter["published_at"] = true;
    filter["draft"] = true;
    filter["prerelease"] = true;
    filter["assets"][0]["name"] = true;
    filter["assets"][0]["browser_download_url"] = true;

    JsonDocument document;
    const DeserializationError parseError = deserializeJson(
        document, http.getStream(), DeserializationOption::Filter(filter));
    http.end();
    if (parseError) {
        snprintf(error, errorCapacity,
                 "Could not read GitHub release data: %s", parseError.c_str());
        return false;
    }

    const char* tag = document["tag_name"] | "";
    if (!tag[0] || (document["draft"] | true) ||
        (document["prerelease"] | true)) {
        snprintf(error, errorCapacity, "GitHub returned no stable firmware release");
        return false;
    }
    if (strlen(tag) >= versionCapacity) {
        snprintf(error, errorCapacity, "GitHub release version is too long");
        return false;
    }
    const char* publishedAt = document["published_at"] | "";
    if (releaseDateCapacity < 11 || strlen(publishedAt) < 10) {
        snprintf(error, errorCapacity, "GitHub release date is missing");
        return false;
    }
    for (size_t i = 0; i < 10; ++i) {
        if ((i == 4 || i == 7) ? publishedAt[i] != '-' :
            (publishedAt[i] < '0' || publishedAt[i] > '9')) {
            snprintf(error, errorCapacity, "GitHub returned an invalid release date");
            return false;
        }
    }

    snprintf(version, versionCapacity, "%s", tag);
    memcpy(releaseDate, publishedAt, 10);
    releaseDate[10] = '\0';
    const char* binaryUrl = nullptr;
    for (JsonObjectConst asset : document["assets"].as<JsonArrayConst>()) {
        if (strcmp(asset["name"] | "", RELEASE_ASSET_NAME) == 0) {
            binaryUrl = asset["browser_download_url"] | "";
            break;
        }
    }
#ifdef H705_USB
    if (!binaryUrl) {
        assetUrl[0] = 0;
        return true; // LCD-only release
    }
#endif
    if (!binaryUrl || !binaryUrl[0]) {
        snprintf(error, errorCapacity,
                 "Latest release does not include %s", RELEASE_ASSET_NAME);
        return false;
    }

    const size_t urlLength = strlen(binaryUrl);
    const size_t prefixLength = strlen(RELEASE_ASSET_PREFIX);
    const size_t assetNameLength = strlen(RELEASE_ASSET_NAME);
    if (urlLength >= assetUrlCapacity || urlLength <= assetNameLength ||
        strncmp(binaryUrl, RELEASE_ASSET_PREFIX, prefixLength) != 0 ||
        strcmp(binaryUrl + urlLength - assetNameLength,
               RELEASE_ASSET_NAME) != 0 ||
        binaryUrl[urlLength - assetNameLength - 1] != '/') {
        snprintf(error, errorCapacity, "Latest release has an invalid firmware URL");
        return false;
    }

    snprintf(assetUrl, assetUrlCapacity, "%s", binaryUrl);
    return true;
}

void firmwareUpdateWorker(void*);

// Only the main loop starts operations. A new worker waits for the caller to
// publish the state and, for an installation, to finish stopping playback.
TaskHandle_t prepareUpdateWorker(UpdateOperation operation, bool& memoryLimited) {
    TaskHandle_t worker = nullptr;
    // Leave room for both TLS records plus handshake and playback allocations.
    // A single large record must still fit after the task stack is allocated.
    constexpr size_t tlsBudget = 48 * 1024;
    const bool protectAudio = operation == UpdateOperation::Check &&
        (playbackState.running || sdPlaybackActive);
    constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (protectAudio &&
        (heap_caps_get_free_size(internal) < UPDATE_STACK_BYTES + tlsBudget + 12 * 1024 ||
         heap_caps_get_largest_free_block(internal) < UPDATE_STACK_BYTES + 18 * 1024)) {
        memoryLimited = true;
        return nullptr;
    }
    if (xTaskCreatePinnedToCore(firmwareUpdateWorker, "firmwareUpdate", UPDATE_STACK_BYTES,
                                nullptr, 1, &worker, 0) != pdPASS) {
        memoryLimited = true;
        return nullptr;
    }
    return worker;
}

bool deferBackgroundWork();

bool queueFirmwareUpdateCheck(bool& memoryLimited) {
    memoryLimited = false;
    if (deferBackgroundWork()) {
        memoryLimited = true;
        return false;
    }
    struct tm timeInfo;
    if (!WiFi.isConnected() || !readLocalClock(timeInfo)) return false;
    const auto state = getFirmwareUpdateSnapshot().state;
    if (state == FirmwareUpdateState::Checking || state == FirmwareUpdateState::Installing)
        return false;
    TaskHandle_t worker = prepareUpdateWorker(UpdateOperation::Check, memoryLimited);
    if (!worker) return false;
    portENTER_CRITICAL(&firmwareUpdateMux);
    firmwareUpdate.state = FirmwareUpdateState::Checking;
    firmwareUpdate.latestVersion[0] = '\0';
    firmwareUpdate.latestReleaseDate[0] = '\0';
    firmwareUpdate.progress = 0;
    snprintf(firmwareUpdate.message, sizeof(firmwareUpdate.message),
             "Checking GitHub for updates...");
    firmwareAssetUrl[0] = '\0';
    portEXIT_CRITICAL(&firmwareUpdateMux);

#ifdef H705_USB
    updateDismissed = false;
    briefLabel = UpdateLabel::Check;
    firmwareInstallConfirmationVisible = false;
#endif
    lastFirmwareUpdateCheck = millis();
    firmwareInitialCheckPending = false;
    xTaskNotify(worker, uint32_t(UpdateOperation::Check), eSetValueWithOverwrite);
    return true;
}

bool queueFirmwareUpdateInstall(bool& memoryLimited) {
    if (sdJobPending || !WiFi.isConnected() ||
        getFirmwareUpdateSnapshot().state != FirmwareUpdateState::Available ||
        !firmwareAssetUrl[0]) return false;
    TaskHandle_t worker = prepareUpdateWorker(UpdateOperation::Install, memoryLimited);
    if (!worker) return false;
    portENTER_CRITICAL(&firmwareUpdateMux);
    firmwareUpdate.state = FirmwareUpdateState::Installing;
    firmwareUpdate.progress = 0;
    snprintf(firmwareUpdate.message, sizeof(firmwareUpdate.message),
             "Stopping playback before firmware installation...");
    portEXIT_CRITICAL(&firmwareUpdateMux);

    radioPlaybackStopped = true;
    sdPlaybackActive = false;
    sdPaused = false;
    sdArtwork.reset();
    sdAlacPlayback = false;
    selectedStationIndex = -1;
    requestedStationIndex = NO_STATION;
    trackArtist[0] = '\0';
    trackAlbum[0] = '\0';
    trackTitle[0] = '\0';
    if (audioInitialized) stopPlayerAudio();
    xTaskNotify(worker, uint32_t(UpdateOperation::Install), eSetValueWithOverwrite);
    return true;
}

void checkForFirmwareUpdate() {
    char version[32];
    char releaseDate[11];
    char assetUrl[sizeof(firmwareAssetUrl)];
    char error[sizeof(firmwareUpdate.message)];
    if (!getLatestFirmwareRelease(version, sizeof(version), releaseDate,
                                  sizeof(releaseDate), assetUrl,
                                  sizeof(assetUrl), error, sizeof(error))) {
        setFirmwareUpdateStatus(FirmwareUpdateState::CheckUnavailable, error);
        return;
    }
    uint32_t versionParts[3];
    if (!parseFirmwareVersion(version, versionParts)) {
        setFirmwareUpdateStatus(FirmwareUpdateState::CheckUnavailable,
                                "Latest release tag is not MAJOR.MINOR.PATCH");
        return;
    }
    if (!isFirmwareVersionNewer(version, FIRMWARE_VERSION)) {
        setFirmwareUpdateResult(FirmwareUpdateState::UpToDate, version,
                                releaseDate, nullptr,
                                "Firmware is up to date");
        recordSerialDiagnostic("[OTA] Firmware is up to date (%s)\n",
                                      version);
        return;
    }

    if (!assetUrl[0]) {
        setFirmwareUpdateResult(FirmwareUpdateState::UpToDate, version, releaseDate,
                                nullptr, "No compatible H705 USB update in this release");
        return;
    }
    setFirmwareUpdateResult(FirmwareUpdateState::Available, version,
                            releaseDate, assetUrl,
                            "A firmware update is available");
    recordSerialDiagnostic("[OTA] Firmware update available: %s\n",
                                  version);
}

void installFirmwareUpdate() {
    char assetUrl[sizeof(firmwareAssetUrl)];
    portENTER_CRITICAL(&firmwareUpdateMux);
    snprintf(assetUrl, sizeof(assetUrl), "%s", firmwareAssetUrl);
    portEXIT_CRITICAL(&firmwareUpdateMux);
    if (!assetUrl[0]) {
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed,
                                "Firmware download URL is missing");
        return;
    }

    WiFiClientSecure secureClient;
    secureClient.useBuiltinCACertBundle();
    HTTPClient http;
    http.setConnectTimeout(15000);
    http.setTimeout(30000);
    http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
    if (!http.begin(secureClient, assetUrl)) {
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed,
                                "Could not start firmware download");
        return;
    }

    const int statusCode = http.GET();
    if (statusCode != HTTP_CODE_OK) {
        char message[sizeof(firmwareUpdate.message)];
        if (statusCode < 0) {
            const String reason = http.errorToString(statusCode);
            snprintf(message, sizeof(message), "Download failed: %s",
                     reason.c_str());
        } else {
            snprintf(message, sizeof(message), "Firmware download returned HTTP %d",
                     statusCode);
        }
        http.end();
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed, message);
        return;
    }

    const int contentLength = http.getSize();
    if (contentLength <= 0 ||
        static_cast<size_t>(contentLength) > ESP.getFreeSketchSpace()) {
        http.end();
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed,
                                "Firmware image size is invalid or exceeds the OTA slot");
        return;
    }
    if (!Update.begin(static_cast<size_t>(contentLength), U_FLASH)) {
        const String reason = Update.errorString();
        http.end();
        char message[sizeof(firmwareUpdate.message)];
        snprintf(message, sizeof(message), "Could not start update: %s",
                 reason.c_str());
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed, message);
        return;
    }

    uint8_t buffer[4096];
    size_t written = 0;
    auto* stream = http.getStreamPtr();
    if (!stream) {
        http.end();
        Update.abort();
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed,
                                "Firmware download stream is unavailable");
        return;
    }
    while (written < static_cast<size_t>(contentLength)) {
        const int available = stream->available();
        if (available <= 0) {
            if (!http.connected()) break;
            vTaskDelay(1);
            continue;
        }
        const size_t requested = min(
            min(static_cast<size_t>(available), sizeof(buffer)),
            static_cast<size_t>(contentLength) - written);
        const size_t received = stream->readBytes(buffer, requested);
        if (!received) break;
        const size_t stored = Update.write(buffer, received);
        if (stored != received) break;
        written += stored;
        portENTER_CRITICAL(&firmwareUpdateMux);
        firmwareUpdate.progress = static_cast<uint8_t>(
            written * 100 / static_cast<size_t>(contentLength));
        portEXIT_CRITICAL(&firmwareUpdateMux);
    }
    http.end();
    if (written != static_cast<size_t>(contentLength)) {
        Update.abort();
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed,
                                "Firmware download was incomplete");
        return;
    }
    if (!Update.end() || !Update.isFinished()) {
        const String reason = Update.errorString();
        char message[sizeof(firmwareUpdate.message)];
        snprintf(message, sizeof(message), "Firmware validation failed: %s",
                 reason.c_str());
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed, message);
        return;
    }

    setFirmwareUpdateStatus(FirmwareUpdateState::Installing,
                            "Firmware installed; restarting...");
    portENTER_CRITICAL(&firmwareUpdateMux);
    firmwareUpdate.progress = 100;
    portEXIT_CRITICAL(&firmwareUpdateMux);
    delay(500);
    ESP.restart();
}

void firmwareUpdateWorker(void*) {
    uint32_t operation = 0;
    xTaskNotifyWait(0, UINT32_MAX, &operation, portMAX_DELAY);
    if (operation == uint32_t(UpdateOperation::Check)) checkForFirmwareUpdate();
    else if (operation == uint32_t(UpdateOperation::Install)) installFirmwareUpdate();
    lastUpdateStackFree.store(uxTaskGetStackHighWaterMark(nullptr), std::memory_order_relaxed);
    vTaskDelete(nullptr);
}

void handleFirmwareUpdateStatus() {
    const FirmwareUpdateSnapshot snapshot = getFirmwareUpdateSnapshot();
    const char* state = "idle";
    switch (snapshot.state) {
    case FirmwareUpdateState::Idle: state = "idle"; break;
    case FirmwareUpdateState::Checking: state = "checking"; break;
    case FirmwareUpdateState::Available: state = "available"; break;
    case FirmwareUpdateState::UpToDate: state = "upToDate"; break;
    case FirmwareUpdateState::Installing: state = "installing"; break;
    case FirmwareUpdateState::CheckUnavailable: state = "checkUnavailable"; break;
    case FirmwareUpdateState::Failed: state = "failed"; break;
    }
    JsonDocument document;
    document["state"] = state;
    document["currentVersion"] = FIRMWARE_VERSION;
    document["currentReleaseDate"] = FIRMWARE_RELEASE_DATE;
    document["latestVersion"] = snapshot.latestVersion;
    document["latestReleaseDate"] = snapshot.latestReleaseDate;
    document["progress"] = snapshot.progress;
    document["message"] = snapshot.message;
    document["updateAvailable"] =
        snapshot.state == FirmwareUpdateState::Available;
    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handleFirmwareUpdateCheck() {
    if (!WiFi.isConnected()) {
        sendJsonError(409, "Connect the radio to Wi-Fi before checking for updates");
        return;
    }
    struct tm timeInfo;
    if (!readLocalClock(timeInfo)) {
        sendJsonError(409, "Wait for the radio clock to synchronize before checking for updates");
        return;
    }
    bool memoryLimited = false;
    if (!queueFirmwareUpdateCheck(memoryLimited)) {
        if (memoryLimited) sendJsonError(503, "Insufficient free RAM for firmware update. Try again later.");
        else sendJsonError(409, "A firmware update operation is already in progress");
        return;
    }
    radioWebServer.send(202, "application/json", "{\"ok\":true}");
}

void handleFirmwareUpdateInstall() {
    if (!WiFi.isConnected()) {
        sendJsonError(409, "Connect the radio to Wi-Fi before installing updates");
        return;
    }
    bool memoryLimited = false;
    if (!queueFirmwareUpdateInstall(memoryLimited)) {
        if (memoryLimited) sendJsonError(503, "Insufficient free RAM for firmware update. Try again later.");
        else sendJsonError(409, "No firmware update is available to install");
        return;
    }
    radioWebServer.send(202, "application/json", "{\"ok\":true}");
}

// Batch ArduinoJson's small writes into HTTP chunks, including across records.
class StationResponseWriter {
public:
    size_t write(uint8_t byte) { return write(&byte, 1); }

    size_t write(const uint8_t* data, size_t length) {
        size_t remaining = length;
        while (remaining) {
            const size_t n = std::min(remaining, sizeof(buffer) - used);
            memcpy(buffer + used, data, n);
            used += n;
            data += n;
            remaining -= n;
            if (used == sizeof(buffer)) flush();
        }
        return length;
    }

    void flush() {
        if (used) radioWebServer.sendContent(buffer, used);
        used = 0;
    }

private:
    char buffer[512];
    size_t used = 0;
};

void sendRadioStationList() {
    JsonDocument station;
    // Allocate the fields before sending headers. The strings below
    // reference the active list for the duration of this synchronous response.
    station["id"] = 0U;
    station["name"] = "";
    station["url"] = "";
    station["volume"] = 0;
    station["hasIcon"] = false;
    station["iconVersion"] = 0U;
    if (station.overflowed()) {
        sendJsonError(503, "Not enough memory to send the station list");
        return;
    }
    radioWebServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
    radioWebServer.send(200, "application/json", "");
    radioWebServer.sendContent("{\"stations\":[");
    StationResponseWriter writer;
    for (size_t i = 0; i < radioStationCount; ++i) {
        station["id"] = radioStations[i].id;
        station["name"] = JsonString(radioStations[i].name, true);
        station["url"] = JsonString(radioStations[i].url, true);
        station["volume"] = radioStations[i].volume;
        station["hasIcon"] = radioStations[i].iconExtension != nullptr;
        station["iconVersion"] = radioStations[i].iconVersion;
        if (i) writer.write(',');
        serializeJson(station, writer);
    }
    writer.flush();
    radioWebServer.sendContent("],\"version\":" + String(stationListVersion) + "}");
    radioWebServer.sendContent("", 0);
}

bool normalizeSdPath(const String& requested, char* normalized,
                     size_t normalizedSize) {
    if (normalizedSize < 2 || requested.length() >= normalizedSize ||
        requested.indexOf('\\') >= 0 || requested.indexOf(':') >= 0) {
        return false;
    }

    size_t written = 0;
    normalized[written++] = '/';
    int position = 0;
    while (position < requested.length()) {
        while (position < requested.length() && requested[position] == '/') {
            ++position;
        }
        const int segmentStart = position;
        while (position < requested.length() && requested[position] != '/') {
            const char character = requested[position++];
            if (static_cast<uint8_t>(character) < 0x20 || character == 0x7f) {
                return false;
            }
        }
        if (position == segmentStart) continue;

        const String segment = requested.substring(segmentStart, position);
        if (segment == "." || segment == "..") {
            if (segment == "..") return false;
            continue;
        }
        if (written > 1) {
            if (written + 1 >= normalizedSize) return false;
            normalized[written++] = '/';
        }
        if (segment.length() >= normalizedSize - written) return false;
        memcpy(normalized + written, segment.c_str(), segment.length());
        written += segment.length();
    }
    normalized[written] = '\0';
    return true;
}

void sendPlayerState();

bool isSupportedSdAudioFile(const String& path) {
    String lowerPath = path;
    lowerPath.toLowerCase();
    return lowerPath.endsWith(".aac") || lowerPath.endsWith(".mp3") ||
           lowerPath.endsWith(".ogg") || lowerPath.endsWith(".wav") ||
           lowerPath.endsWith(".flac") || lowerPath.endsWith(".opus") ||
           lowerPath.endsWith(".m4a") || lowerPath.endsWith(".alac") ||
           lowerPath.endsWith(".caf");
}

constexpr size_t SD_UPLOAD_CHUNK_BYTES = 64 * 1024;
constexpr uint32_t SD_UPLOAD_TIMEOUT_MS = 120000;
constexpr uint32_t SD_UPLOAD_CLEANUP_RETRY_MS = 2000;
struct SdUploadSession {
    uint32_t id = 0;
    uint32_t size = 0;
    uint32_t received = 0;
    uint32_t updatedAt = 0;
    bool cleanupPending = false;
    char token[64] = "";
    char destination[SD_PATH_MAX] = "";
    char temporary[32] = "";
};
SdUploadSession sdUpload;
SdUploadSession lastCompletedSdUpload;
// Keep only the last interrupted session, never a live file handle.
SdUploadSession interruptedUpload;
uint64_t interruptedIdentity = 0;
std::unique_ptr<uint8_t, decltype(&free)> sdUploadChunk(nullptr, &free);
size_t sdUploadChunkSize = 0;
bool sdUploadChunkComplete = false;

void onSdContentsChanged(const char* path, bool uploaded);

bool matchesSdSession() {
    return sdCardReady && !sdSuspect && radioWebServer.arg("generation") == String(sdGeneration);
}

bool canWriteSdCard() {
    return sdCardReady && !sdSuspect && wifiCredentialsConfigured && !wifiAPActive &&
        !sdPlaybackActive && !playbackState.running &&
        (radioPlaybackStopped || requestedStationIndex >= radioStationCount) &&
        getFirmwareUpdateSnapshot().state != FirmwareUpdateState::Installing;
}

bool authorizeSdWrite() {
    if (radioWebServer.header("X-SD-Write") != "1") {
        sendJsonError(403, "SD write requests must come from the player");
        return false;
    }
    if (!matchesSdSession() || !canWriteSdCard() || !checkSdIdentity()) {
        sendJsonError(409, matchesSdSession() ? "SD uploads and deletion require idle playback"
                                            : "SD card removed or changed");
        return false;
    }
    return true;
}

bool discardSdUpload() {
    if (!sdCardReady || sdSuspect || !checkSdIdentity()) return false;
    if (sdUpload.id && SD.exists(sdUpload.temporary) && !SD.remove(sdUpload.temporary)) {
        sdUpload.cleanupPending = true;
        sdUpload.updatedAt = millis();
        return false;
    }
    sdUpload = {};
    sdUsedBytes = SD.usedBytes();
    return true;
}

void expireSdUpload(uint32_t now) {
    const uint32_t timeout = sdUpload.cleanupPending ? SD_UPLOAD_CLEANUP_RETRY_MS : SD_UPLOAD_TIMEOUT_MS;
    if (sdUpload.id && static_cast<int32_t>(now - sdUpload.updatedAt) >= int32_t(timeout) && canWriteSdCard()) {
        discardSdUpload();
    }
}

void sendSdUploadPosition(const SdUploadSession& upload) {
    char response[64];
    snprintf(response, sizeof(response), "{\"id\":%lu,\"offset\":%lu}",
             static_cast<unsigned long>(upload.id), static_cast<unsigned long>(upload.received));
    radioWebServer.send(200, "application/json", response);
}

void handleStartSdUpload() {
    if (!authorizeSdWrite()) return;
    expireSdUpload(millis());
    JsonDocument request;
    if (deserializeJson(request, radioWebServer.arg("plain")) ||
        !request["size"].is<uint32_t>() || !request["path"].is<const char*>() ||
        !request["name"].is<const char*>()) {
        sendJsonError(400, "Expected a folder, filename and file size");
        return;
    }
    const uint32_t size = request["size"].as<uint32_t>();
    const char* name = request["name"];
    const char* token = request["token"] | "";
    char folder[SD_PATH_MAX];
    char destination[SD_PATH_MAX];
    if (!size || !name[0] || name[0] == '.' || strpbrk(name, "/\\:*?\"<>|") ||
        !isSupportedSdAudioFile(name) ||
        !normalizeSdPath(request["path"].as<const char*>(), folder, sizeof(folder))) {
        sendJsonError(400, "Invalid filename, folder or unsupported audio file");
        return;
    }
    const int length = snprintf(destination, sizeof(destination), "%s%s%s", folder,
                                strcmp(folder, "/") == 0 ? "" : "/", name);
    char normalized[SD_PATH_MAX];
    if (length <= 0 || length >= sizeof(destination) ||
        !normalizeSdPath(destination, normalized, sizeof(normalized))) {
        sendJsonError(400, "Invalid SD destination path");
        return;
    }
    if (strlen(token) >= sizeof(sdUpload.token)) {
        sendJsonError(400, "Invalid upload token");
        return;
    }
    const auto sameUpload = [&](const SdUploadSession& upload) {
        return upload.id && token[0] && strcmp(upload.token, token) == 0 &&
            upload.size == size && strcmp(upload.destination, destination) == 0;
    };
    if (sameUpload(lastCompletedSdUpload) && SD.exists(destination)) {
        sendSdUploadPosition(lastCompletedSdUpload);
        return;
    }
    if (sdUpload.id) {
        if (sdUpload.cleanupPending) {
            sendJsonError(409, "Waiting to remove an unfinished SD upload");
        } else if (sameUpload(sdUpload)) {
            sdUpload.updatedAt = millis();
            sendSdUploadPosition(sdUpload);
        } else {
            sendJsonError(409, "Another SD upload is in progress");
        }
        return;
    }
    if (interruptedIdentity && interruptedIdentity == sdIdentity && sameUpload(interruptedUpload)) {
        File part = SD.open(interruptedUpload.temporary, FILE_READ);
        const bool intact = part && !part.isDirectory() && part.size() == interruptedUpload.received &&
                            interruptedUpload.received < size;
        part.close();
        if (intact && !SD.exists(destination)) {
            sdUpload = interruptedUpload;
            do { sdUpload.id = esp_random(); } while (!sdUpload.id || sdUpload.id == interruptedUpload.id);
            sdUpload.updatedAt = millis();
            interruptedUpload = {};
            interruptedIdentity = 0;
            sendSdUploadPosition(sdUpload);
            return;
        }
        // Never append to or delete a partial file whose size changed offline.
        interruptedIdentity = 0;
        interruptedUpload = {};
    }
    File directory = SD.open(folder, FILE_READ);
    if (!directory || !directory.isDirectory()) {
        sendJsonError(404, "Destination folder not found");
        return;
    }
    directory.close();
    if (SD.exists(destination)) {
        sendJsonError(409, "A file with this name already exists");
        return;
    }
    if (uint64_t(size) > sdTotalBytes - min(sdTotalBytes, sdUsedBytes)) {
        sendJsonError(507, "Not enough space on the SD card");
        return;
    }
    do {
        sdUpload.id = esp_random();
        snprintf(sdUpload.temporary, sizeof(sdUpload.temporary), "/.radio-upload-%08lx.part",
                 static_cast<unsigned long>(sdUpload.id));
    } while (!sdUpload.id || SD.exists(sdUpload.temporary));
    sdUpload.size = size;
    sdUpload.updatedAt = millis();
    strlcpy(sdUpload.destination, destination, sizeof(sdUpload.destination));
    strlcpy(sdUpload.token, token, sizeof(sdUpload.token));
    sendSdUploadPosition(sdUpload);
}

bool matchesSdUpload() {
    return sdUpload.id && !sdUpload.cleanupPending && radioWebServer.arg("id") == String(sdUpload.id);
}

void receiveSdUploadChunk() {
    HTTPUpload& upload = radioWebServer.upload();
    switch (upload.status) {
    case UPLOAD_FILE_START:
        sdUploadChunk.reset();
        sdUploadChunkSize = 0;
        sdUploadChunkComplete = false;
        if (matchesSdUpload() && canWriteSdCard() && radioWebServer.header("X-SD-Write") == "1") {
            sdUploadChunk.reset(static_cast<uint8_t*>(ps_malloc(SD_UPLOAD_CHUNK_BYTES)));
        }
        break;
    case UPLOAD_FILE_WRITE:
        if (!sdUploadChunk) break;
        if (upload.currentSize > SD_UPLOAD_CHUNK_BYTES - sdUploadChunkSize) {
            sdUploadChunk.reset();
            break;
        }
        memcpy(sdUploadChunk.get() + sdUploadChunkSize, upload.buf, upload.currentSize);
        sdUploadChunkSize += upload.currentSize;
        break;
    case UPLOAD_FILE_END:
        sdUploadChunkComplete = sdUploadChunk && sdUploadChunkSize > 0;
        break;
    case UPLOAD_FILE_ABORTED:
        sdUploadChunk.reset();
        sdUploadChunkComplete = false;
        break;
    }
}

void handleSdUploadChunk() {
    auto chunk = std::move(sdUploadChunk);
    const bool complete = sdUploadChunkComplete;
    sdUploadChunkComplete = false;
    if (!authorizeSdWrite()) return;
    if (!matchesSdUpload()) {
        sendJsonError(404, "SD upload expired or was cancelled");
        return;
    }
    if (!complete || !chunk || sdUploadChunkSize > sdUpload.size - sdUpload.received ||
        radioWebServer.arg("offset") != String(sdUpload.received)) {
        sendJsonError(400, "Invalid upload chunk");
        return;
    }
    File file = SD.open(sdUpload.temporary, sdUpload.received ? FILE_APPEND : FILE_WRITE);
    const bool written = file && file.size() == sdUpload.received &&
        file.write(chunk.get(), sdUploadChunkSize) == sdUploadChunkSize;
    file.close();
    if (!written) {
        if (checkSdIdentity()) discardSdUpload();
        sendJsonError(507, "Could not write the file to the SD card");
        return;
    }
    sdUpload.received += sdUploadChunkSize;
    sdUpload.updatedAt = millis();
    const bool finished = sdUpload.received == sdUpload.size;
    if (finished) {
        File staged = SD.open(sdUpload.temporary, FILE_READ);
        const bool fullSize = staged && staged.size() == sdUpload.size;
        staged.close();
        if (!fullSize || SD.exists(sdUpload.destination) ||
            !SD.rename(sdUpload.temporary, sdUpload.destination)) {
            discardSdUpload();
            sendJsonError(409, "Could not save the uploaded file");
            return;
        }
        lastCompletedSdUpload = sdUpload;
        sdUpload = {};
        sdUsedBytes = SD.usedBytes();
        onSdContentsChanged(lastCompletedSdUpload.destination, true);
    }
    radioWebServer.send(200, "application/json", "{}");
}

void handleCancelSdUpload() {
    if (radioWebServer.header("X-SD-Write") != "1") {
        sendJsonError(403, "SD write requests must come from the player");
        return;
    }
    if (!matchesSdSession()) {
        sendJsonError(409, "The SD card has changed");
        return;
    }
    bool cleanupPending = false;
    if (sdUpload.id && (radioWebServer.arg("id") == String(sdUpload.id) ||
                       (sdUpload.token[0] && radioWebServer.arg("token") == sdUpload.token))) {
        if (canWriteSdCard()) {
            cleanupPending = !discardSdUpload();
        } else {
            sdUpload.cleanupPending = true;
            sdUpload.updatedAt = millis() - SD_UPLOAD_CLEANUP_RETRY_MS;
            cleanupPending = true;
        }
    }
    radioWebServer.send(200, "application/json",
                        cleanupPending ? "{\"cleanupPending\":true}" : "{}");
}

void handleDeleteSdFile() {
    if (!authorizeSdWrite()) return;
    char path[SD_PATH_MAX];
    if (!normalizeSdPath(radioWebServer.arg("path"), path, sizeof(path)) ||
        !isSupportedSdAudioFile(path)) {
        sendJsonError(400, "Expected a supported audio file path");
        return;
    }
    File file = SD.open(path, FILE_READ);
    const bool exists = file && !file.isDirectory();
    file.close();
    if (!exists) {
        sendJsonError(404, "SD audio file not found");
        return;
    }
    if (!SD.remove(path)) {
        checkSdIdentity();
        sendJsonError(500, "Could not delete the SD audio file");
        return;
    }
    if (strcasecmp(path, lastCompletedSdUpload.destination) == 0) lastCompletedSdUpload = {};
    sdUsedBytes = SD.usedBytes();
    onSdContentsChanged(path, false);
    radioWebServer.send(200, "application/json", "{}");
}

constexpr uint16_t SD_INDEX_FOLDER_LIMIT = 64;
constexpr uint16_t SD_INDEX_UNUSED = UINT16_MAX;

struct SdIndexEntry {
    char path[SD_PATH_MAX];
    uint64_t size;
    uint16_t parent;
    bool directory;
};

struct SdIndexedFolder {
    char path[SD_PATH_MAX];
    bool scanned;
    bool ready;
    bool truncated;
};

constexpr size_t SD_INDEX_ENTRY_LIMIT =
    (512 * 1024 - SD_INDEX_FOLDER_LIMIT * sizeof(SdIndexedFolder)) / sizeof(SdIndexEntry);
std::unique_ptr<SdIndexEntry, decltype(&free)> sdIndexEntries(nullptr, &free);
std::unique_ptr<SdIndexedFolder, decltype(&free)> sdIndexFolders(nullptr, &free);
uint16_t sdIndexFolderCount = 0;
uint16_t sdIndexScanningFolder = SD_INDEX_UNUSED;
File sdIndexDirectory;
bool sdMusicAvailable = false;

uint16_t findSdIndexFolder(const char* path) {
    for (uint16_t i = 0; i < sdIndexFolderCount; ++i) {
        if (strcasecmp(sdIndexFolders.get()[i].path, path) == 0) return i;
    }
    return SD_INDEX_UNUSED;
}

uint16_t addSdIndexFolder(const char* path) {
    const uint16_t existing = findSdIndexFolder(path);
    if (existing != SD_INDEX_UNUSED) return existing;
    if (sdIndexFolderCount >= SD_INDEX_FOLDER_LIMIT) return SD_INDEX_UNUSED;
    const uint16_t index = sdIndexFolderCount++;
    auto& folder = sdIndexFolders.get()[index];
    folder = {};
    strlcpy(folder.path, path, sizeof(folder.path));
    return index;
}

void clearSdIndexEntries(uint16_t folder) {
    for (size_t i = 0; i < SD_INDEX_ENTRY_LIMIT; ++i) {
        if (sdIndexEntries.get()[i].parent == folder) sdIndexEntries.get()[i].parent = SD_INDEX_UNUSED;
    }
}

void invalidateSdIndexFolder(const char* filePath) {
    char folderPath[SD_PATH_MAX];
    strlcpy(folderPath, filePath, sizeof(folderPath));
    char* slash = strrchr(folderPath, '/');
    if (!slash) return;
    (slash == folderPath ? slash + 1 : slash)[0] = '\0';
    const uint16_t folder = findSdIndexFolder(folderPath);
    if (folder == SD_INDEX_UNUSED) return;
    if (sdIndexScanningFolder == folder) {
        sdIndexDirectory.close();
        sdIndexScanningFolder = SD_INDEX_UNUSED;
    }
    clearSdIndexEntries(folder);
    auto& listing = sdIndexFolders.get()[folder];
    listing.scanned = listing.ready = listing.truncated = false;
}

enum class SdListingRead { End, Skip, TooLong, Entry };

SdListingRead readSdListingEntry(File& directory, const char* path, SdIndexEntry& result) {
    File entry = directory.openNextFile();
    if (!entry) return SdListingRead::End;
    result.directory = entry.isDirectory();
    result.size = result.directory ? 0 : entry.size();
    const char* name = entry.name();
    const char* slash = strrchr(name, '/');
    if (slash) name = slash + 1;
    if (!*name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
        (result.directory ? strcasecmp(name, "System Volume Information") == 0
                          : !isSupportedSdAudioFile(name))) {
        return SdListingRead::Skip;
    }
    const int length = snprintf(result.path, sizeof(result.path), "%s%s%s", path,
                                strcmp(path, "/") == 0 ? "" : "/", name);
    return length < 0 || static_cast<size_t>(length) >= sizeof(result.path)
        ? SdListingRead::TooLong : SdListingRead::Entry;
}

bool stepSdIndex() {
    if (!sdIndexFolderCount) return false;
    if (sdIndexScanningFolder == SD_INDEX_UNUSED) {
        for (uint16_t i = 0; i < sdIndexFolderCount; ++i) {
            if (!sdIndexFolders.get()[i].scanned) {
                sdIndexScanningFolder = i;
                break;
            }
        }
        if (sdIndexScanningFolder == SD_INDEX_UNUSED) return false;
        const auto& folder = sdIndexFolders.get()[sdIndexScanningFolder];
        sdIndexDirectory = SD.open(folder.path, FILE_READ);
        if (sdIndexDirectory && sdIndexDirectory.isDirectory()) return true;
        sdIndexFolders.get()[sdIndexScanningFolder].scanned = true;
        sdIndexDirectory.close();
        sdIndexScanningFolder = SD_INDEX_UNUSED;
        return true;
    }

    auto& folder = sdIndexFolders.get()[sdIndexScanningFolder];
    SdIndexEntry entry = {};
    switch (readSdListingEntry(sdIndexDirectory, folder.path, entry)) {
        case SdListingRead::Skip: return true;
        case SdListingRead::TooLong:
            folder.truncated = true;
            return true;
        case SdListingRead::Entry:
            if (entry.directory) addSdIndexFolder(entry.path);
            else if (entry.size) sdMusicAvailable = true;
            entry.parent = sdIndexScanningFolder;
            for (size_t i = 0; i < SD_INDEX_ENTRY_LIMIT; ++i) {
                if (sdIndexEntries.get()[i].parent != SD_INDEX_UNUSED) continue;
                sdIndexEntries.get()[i] = entry;
                return true;
            }
            // Publish only complete folders. A directory that exceeds the
            // index budget stays available through the existing SD reader.
            clearSdIndexEntries(sdIndexScanningFolder);
            break;
        case SdListingRead::End:
            folder.ready = true;
            break;
    }
    folder.scanned = true;
    sdIndexDirectory.close();
    sdIndexScanningFolder = SD_INDEX_UNUSED;
    return true;
}

void initSdIndex() {
    sdIndexEntries.reset(static_cast<SdIndexEntry*>(ps_malloc(SD_INDEX_ENTRY_LIMIT * sizeof(SdIndexEntry))));
    sdIndexFolders.reset(static_cast<SdIndexedFolder*>(ps_malloc(SD_INDEX_FOLDER_LIMIT * sizeof(SdIndexedFolder))));
    if (!sdIndexEntries || !sdIndexFolders) {
        sdIndexEntries.reset();
        sdIndexFolders.reset();
        return;
    }
    for (size_t i = 0; i < SD_INDEX_ENTRY_LIMIT; ++i) sdIndexEntries.get()[i].parent = SD_INDEX_UNUSED;
    addSdIndexFolder("/");
    sdIndexing = true;
}

uint16_t readySdIndexFolder(const char* path) {
    const uint16_t index = findSdIndexFolder(path);
    return index != SD_INDEX_UNUSED && sdIndexFolders.get()[index].ready ? index : SD_INDEX_UNUSED;
}

// Compare numbered tracks naturally without allocating or sorting the directory.
int compareSdTrackPaths(const char* left, const char* right) {
    const char* originalLeft = left;
    const char* originalRight = right;
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    while (*left && *right) {
        if (digit(*left) && digit(*right)) {
            while (*left == '0') ++left;
            while (*right == '0') ++right;
            const char* leftEnd = left;
            const char* rightEnd = right;
            while (digit(*leftEnd)) ++leftEnd;
            while (digit(*rightEnd)) ++rightEnd;
            if (leftEnd - left != rightEnd - right) return leftEnd - left < rightEnd - right ? -1 : 1;
            const int order = memcmp(left, right, leftEnd - left);
            if (order) return order;
            left = leftEnd;
            right = rightEnd;
        } else {
            const int order = tolower(static_cast<unsigned char>(*left)) -
                              tolower(static_cast<unsigned char>(*right));
            if (order) return order;
            ++left;
            ++right;
        }
    }
    if (*left || *right) return *left ? 1 : -1;
    return strcmp(originalLeft, originalRight);
}

struct SdNavigation {
    File directory;
    char folder[SD_PATH_MAX];
    char candidate[SD_PATH_MAX];
    char searchFrom[SD_PATH_MAX];
    uint32_t trackId;
    uint32_t lastRead;
    int direction;
    int rejectedDirection;
    bool automatic;
    bool ready;
};

SdNavigation sdNavigation{};

bool sdNavigationPending() {
    return sdPlaybackActive && sdNavigation.trackId == sdPlaybackId && sdNavigation.direction &&
           (!sdNavigation.automatic || playbackState.sdDrained);
}

void considerSdNeighbor(const SdIndexEntry& entry) {
    if (entry.directory || !entry.size) return;
    const int order = compareSdTrackPaths(entry.path, sdNavigation.searchFrom);
    const int direction = sdNavigation.direction;
    if (direction > 0 ? order <= 0 : order >= 0) return;
    if (sdNavigation.candidate[0]) {
        const int distance = compareSdTrackPaths(entry.path, sdNavigation.candidate);
        if (direction > 0 ? distance >= 0 : distance <= 0) return;
    }
    strlcpy(sdNavigation.candidate, entry.path, sizeof(sdNavigation.candidate));
}

// Only spend spare SPI bandwidth. Radio needs no SD refills, but a low
// network buffer still takes priority over optional UI work.
bool deferBackgroundWork() {
    if (sdPlaybackActive) {
        return !sdPaused && playbackState.running && !playbackState.sdBuffered &&
            (millis() - sdPlaybackStartedAt < 500 || playbackState.buffers.pressure >= PlaybackBuffer::Low);
    }
    return radioStartup.request && (!radioIsPlaying() ||
        playbackState.buffers.pressure >= PlaybackBuffer::Low);
}

bool sdReadBudget(uint32_t now) {
    if (!sdPlaybackActive) return !deferBackgroundWork();
    if (!playbackState.running || sdPaused || playbackState.sdBuffered) return true;
    if (!playbackState.bufferCapacity) return false;
    if (static_cast<int32_t>(now - sdPlaybackStartedAt) < 500) return false;
    return playbackState.buffers.pressure == PlaybackBuffer::Normal;
}

bool takeSdReadSlot(uint32_t now) {
    static uint32_t lastRead;
    if (!sdReadBudget(now)) return false;
    if (playbackState.running && !sdPaused) {
        const auto& a = playbackState;
        const bool highRate = a.buffers.bytesPerSec >= 300000 || a.buffers.peakReadUs >= 40000;
        if (now - lastRead < (sdPlaybackActive ? (highRate ? 100u : 40u) : 10u)) return false;
        lastRead = now;
    }
    return true;
}

void finishSdNavigation() {
    sdNavigation.directory.close();
    sdNavigation.ready = true;
}

void cancelSdNavigation() {
    sdNavigation.directory.close();
    sdNavigation.direction = 0;
    sdNavigation.rejectedDirection = 0;
}

void beginSdNavigation(int direction, bool automatic) {
    sdNavigation.directory.close();
    sdNavigation.direction = direction;
    sdNavigation.automatic = automatic;
    sdNavigation.ready = false;
    const bool skipRejected = sdNavigation.trackId == sdPlaybackId &&
                              sdNavigation.rejectedDirection == direction;
    strlcpy(sdNavigation.searchFrom, skipRejected ? sdNavigation.candidate : sdPlaybackPath,
            sizeof(sdNavigation.searchFrom));
    sdNavigation.rejectedDirection = 0;
    sdNavigation.trackId = sdPlaybackId;
    sdNavigation.lastRead = millis() - 80;
    sdNavigation.candidate[0] = '\0';
    strlcpy(sdNavigation.folder, sdPlaybackPath, sizeof(sdNavigation.folder));
    char* slash = strrchr(sdNavigation.folder, '/');
    if (slash) (slash == sdNavigation.folder ? slash + 1 : slash)[0] = '\0';
    const uint16_t cached = readySdIndexFolder(sdNavigation.folder);
    if (cached == SD_INDEX_UNUSED) return;

    for (size_t i = 0; i < SD_INDEX_ENTRY_LIMIT; ++i) {
        const auto& entry = sdIndexEntries.get()[i];
        if (entry.parent == cached) considerSdNeighbor(entry);
    }
    finishSdNavigation();
}

void requestAdjacentSdTrack(int direction) {
    if (sdNavigation.trackId == sdPlaybackId && sdNavigation.direction == direction &&
        sdNavigation.automatic) {
        sdNavigation.automatic = false;
        return;
    }
    beginSdNavigation(direction, false);
}

void updateSdNavigation(uint32_t now) {
    if (!sdPlaybackActive) {
        if (sdNavigation.direction) cancelSdNavigation();
        return;
    }
    if (!playbackState.running && !playbackState.sdDrained) return;
    if (sdPaused && !sdNavigationPending()) return;
    if (sdNavigation.trackId != sdPlaybackId || !sdNavigation.direction)
        beginSdNavigation(1, true);

    const bool ended = playbackState.sdDrained && !playbackState.running && !sdPaused;
    if (sdNavigation.ready) {
        if (sdNavigation.automatic && !ended) return;
        if (!sdNavigation.candidate[0]) {
            sdNavigation.direction = 0;
            if (ended) finishSdPlayback("SD playback finished");
            return;
        }
        if (!sdReadBudget(now)) return;
        const int direction = sdNavigation.direction;
        sdNavigation.direction = 0;
        const char* error = playSdFile(sdNavigation.candidate, sdNavigation.automatic);
        if (error && sdPlaybackActive) {
            recordSerialDiagnostic("[SD] %s: %s", sdNavigation.candidate, error);
            // Advance the search key even when a bad file is skipped at EOF.
            if (ended || error == SD_RATE_ERROR) sdNavigation.rejectedDirection = direction;
            if (ended) beginSdNavigation(1, true);
        }
        return;
    }
    if (playbackState.running && !sdPaused && now - sdNavigation.lastRead < 80) return;
    if (!takeSdReadSlot(now)) return;
    sdNavigation.lastRead = now;
    if (!sdNavigation.directory) {
        sdNavigation.directory = SD.open(sdNavigation.folder, FILE_READ);
        if (!sdNavigation.directory || !sdNavigation.directory.isDirectory()) finishSdNavigation();
        return;
    }
    SdIndexEntry entry{};
    switch (readSdListingEntry(sdNavigation.directory, sdNavigation.folder, entry)) {
        case SdListingRead::Entry: considerSdNeighbor(entry); break;
        case SdListingRead::End: finishSdNavigation(); break;
        default: break;
    }
}

constexpr size_t SD_PAGE_SIZE = 32;

// A persistent directory cursor makes forward paging linear. Read one extra
// entry to distinguish a full last page from a page with a successor.
struct SdPage {
    char path[SD_PATH_MAX] = {};
    File directory;
    std::unique_ptr<SdIndexEntry, decltype(&free)> entries{nullptr, &free};
    uint32_t offset = 0, skip = 0, lastRequest = 0;
    size_t count = 0;
    bool ready = false, truncated = false;
    const char* error = nullptr;

    bool more() const { return count > SD_PAGE_SIZE; }

    void complete() {
        // Keep the lookahead entry in its original slot for the next page.
        auto* first = entries.get();
        std::sort(first, first + min(count, SD_PAGE_SIZE),
            [](const SdIndexEntry& a, const SdIndexEntry& b) {
                if (a.directory != b.directory) return a.directory;
                return compareSdTrackPaths(a.path, b.path) < 0;
            });
        ready = true;
    }

    void clear() {
        directory.close();
        path[0] = 0;
        entries.reset();
        count = 0;
        ready = truncated = false;
        error = nullptr;
    }

    void request(const char* folder, uint32_t start) {
        lastRequest = millis();
        const bool same = !strcmp(path, folder);
        if (same && start == offset && !error) return;
        const bool forward = same && directory && more() && start == offset + SD_PAGE_SIZE;
        if (!forward) directory.close();
        if (!entries && ESP.getFreePsram() >= 256 * 1024) entries.reset(static_cast<SdIndexEntry*>(
            ps_malloc((SD_PAGE_SIZE + 1) * sizeof(SdIndexEntry))));
        strlcpy(path, folder, sizeof(path));
        offset = start;
        count = 0;
        skip = start;
        ready = truncated = false;
        error = nullptr;
        if (!entries) {
            error = "Not enough memory for folder";
            return;
        }
        const uint16_t cached = readySdIndexFolder(path);
        if (cached != SD_INDEX_UNUSED) {
            directory.close();
            truncated = sdIndexFolders.get()[cached].truncated;
            for (size_t i = 0; i < SD_INDEX_ENTRY_LIMIT && !more(); ++i) {
                const auto& entry = sdIndexEntries.get()[i];
                if (entry.parent != cached) continue;
                if (skip) --skip;
                else entries.get()[count++] = entry;
            }
            complete();
        } else if (forward) {
            entries.get()[0] = entries.get()[SD_PAGE_SIZE];
            count = 1;
            skip = 0;
        }
    }

    void step(uint32_t now) {
        if (!path[0] || ready || error || !takeSdReadSlot(now)) return;
        if (!directory) {
            directory = SD.open(path, FILE_READ);
            if (!directory || !directory.isDirectory()) {
                directory.close();
                error = "Could not open folder";
            }
            return;
        }
        switch (readSdListingEntry(directory, path, entries.get()[count])) {
            case SdListingRead::Entry:
                if (skip) --skip;
                else ++count;
                if (more()) complete();
                break;
            case SdListingRead::End:
                directory.close();
                complete();
                break;
            case SdListingRead::TooLong: truncated = true; break;
            default: break;
        }
    }
};

SdPage webPages[2], touchPage;
uint32_t sdContentsVersion = 0;

void updateWebPages(uint32_t now) {
    static unsigned next;
    for (auto& page : webPages) {
        if (page.path[0] && now - page.lastRequest > 30000) page.clear();
    }
    auto& page = webPages[next];
    page.step(now);
    webPages[next ^ 1].step(now);
    next ^= 1;
}

void handleGetSdListing() {
    if (wifiAPActive || !wifiCredentialsConfigured) {
        sendJsonError(409, "SD browsing is unavailable during Wi-Fi setup");
        return;
    }

    char path[SD_PATH_MAX];
    if (!normalizeSdPath(radioWebServer.arg("path"), path, sizeof(path))) {
        sendJsonError(400, "Invalid SD card path");
        return;
    }

    JsonDocument document;
    document["mounted"] = sdCardReady;
    document["generation"] = sdGeneration;
    document["version"] = sdContentsVersion;
    document["path"] = path;
    document["cardBytes"] = sdCardBytes;
    const uint64_t totalBytes = sdTotalBytes;
    const uint64_t usedBytes = sdUsedBytes;
    document["filesystemBytes"] = totalBytes;
    document["usedBytes"] = usedBytes;
    document["freeBytes"] = totalBytes > usedBytes ? totalBytes - usedBytes : 0;
    document["playingPath"] = sdPlaybackActive ? sdPlaybackPath : "";
    document["truncated"] = false;
    JsonArray entries = document["entries"].to<JsonArray>();

    if (sdCardReady) {
        const long offset = radioWebServer.arg("offset").toInt();
        if (offset < 0 || offset % SD_PAGE_SIZE) {
            sendJsonError(400, "Invalid page offset");
            return;
        }
        SdPage* page = &webPages[0];
        for (auto& slot : webPages) {
            if (strcmp(slot.path, path) == 0 && slot.offset == uint32_t(offset)) {
                page = &slot;
                break;
            }
            if (!strcmp(slot.path, path) && slot.offset + SD_PAGE_SIZE == offset && slot.more())
                page = &slot;
            else if (strcmp(page->path, path) && (!slot.path[0] ||
                     millis() - slot.lastRequest > millis() - page->lastRequest)) page = &slot;
        }
        page->request(path, offset);
        if (page->error) {
            sendJsonError(503, page->error);
            return;
        }
        document["pending"] = !page->ready;
        document["more"] = page->more();
        document["truncated"] = page->truncated;
        document["pageSize"] = SD_PAGE_SIZE;
        for (size_t i = 0; page->ready && i < min(page->count, SD_PAGE_SIZE); ++i) {
            const auto& entry = page->entries.get()[i];
            const char* slash = strrchr(entry.path, '/');
            JsonObject item = entries.add<JsonObject>();
            item["name"] = String(slash ? slash + 1 : entry.path);
            item["path"] = String(entry.path);
            item["directory"] = entry.directory;
            item["size"] = entry.size;
            item["playable"] = !entry.directory;
            item["playing"] = sdPlaybackActive && strcmp(entry.path, sdPlaybackPath) == 0;
        }
    }

    if (document.overflowed()) {
        sendJsonError(503, "Not enough memory to list the SD card directory");
        return;
    }
    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handlePlaySdFile() {
    if (rejectDuringFirmwareInstall()) return;
    if (wifiAPActive || !wifiCredentialsConfigured) {
        sendJsonError(409, "SD playback is unavailable during Wi-Fi setup");
        return;
    }
    if (!matchesSdSession()) {
        sendJsonError(409, "The SD card has changed or is not mounted");
        return;
    }

    JsonDocument document;
    if (deserializeJson(document, radioWebServer.arg("plain")) ||
        !document["path"].is<const char*>()) {
        sendJsonError(400, "Expected an SD card file path");
        return;
    }
    char path[SD_PATH_MAX];
    const char* requestedPath = document["path"];
    if (!normalizeSdPath(String(requestedPath), path, sizeof(path))) {
        sendJsonError(400, "Invalid SD card file path");
        return;
    }
    if (!isSupportedSdAudioFile(path)) {
        sendJsonError(415, "Unsupported audio format");
        return;
    }
    if (const char* error = playSdFile(path)) {
        sendJsonError(422, error);
        return;
    }
    sendPlayerState();
}

void sendPlaybackArtwork(File& file, const char* contentType) {
    constexpr size_t blockSize = 16 * 1024;
    std::unique_ptr<uint8_t, decltype(&free)> block(static_cast<uint8_t*>(ps_malloc(blockSize)), &free);
    if (!block) {
        radioWebServer.streamFile(file, contentType);
        return;
    }

    size_t remaining = file.size();
    radioWebServer.setContentLength(remaining);
    radioWebServer.send(200, contentType, "");
    auto& client = radioWebServer.client();
    while (remaining) {
        const size_t requested = std::min(remaining, blockSize);
        const size_t count = file.read(block.get(), requested);
        if (count != requested || client.write(block.get(), count) != count) break;
        remaining -= count;
    }
    if (remaining) client.stop();
}

void handleGetSdArtwork() {
    if (!sdPlaybackActive || !sdArtwork) {
        sendJsonError(404, "No SD track artwork is available");
        return;
    }

    radioWebServer.sendHeader("Cache-Control", "no-store");
    radioWebServer.setContentLength(sdArtworkSize);
    radioWebServer.send(200, sdArtworkIsJpeg ? "image/jpeg" : "image/png", "");
    auto& client = radioWebServer.client();
    constexpr size_t blockSize = 16 * 1024;
    size_t sent = 0;
    while (sent < sdArtworkSize) {
        const size_t count = std::min<size_t>(sdArtworkSize - sent, blockSize);
        if (client.write(sdArtwork.get() + sent, count) != count) {
            client.stop();
            break;
        }
        sent += count;
    }
}

uint32_t sdTrackDuration() {
    return sdAlacPlayback ? playbackState.alacDuration : playbackState.duration;
}

bool sdTrackCanSeek() {
    return sdPlaybackActive && !sdPaused && playbackState.running && sdTrackDuration() > 1 &&
           (sdAlacPlayback ? playbackState.alacCanSeek :
            playbackState.bitrate > 0 && playbackState.filePosition > 0);
}

void sendPlayerState() {
    JsonDocument document;
    const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
    document["stationListVersion"] = stationListVersion;
    const size_t station = visibleStationIndex();
    document["stationId"] = station != NO_STATION ? radioStations[station].id : 0U;
    document["stationName"] = mainStationName();
    if (station != NO_STATION && radioStations[station].iconExtension)
        document["stationIconVersion"] = radioStations[station].iconVersion;
    document["artist"] = trackArtist;
    document["album"] = sdPlaybackActive ? trackAlbum : "";
    document["title"] = trackTitle;
    document["status"] = sdPaused ? "Paused" : radioStatus;
    if (sdNoticeVisible) document["playbackNotice"] = sdNotice;
    document["codec"] = codecBadgeText;
    const auto* codecIcon = codecIcons[static_cast<size_t>(codecBadgeIcon)];
    document["codecIcon"] = codecIcon ? codecIcon->name + sizeof("codec-") - 1 : "";
    document["playing"] = radioIsPlaying() && !sdPaused;
    document["deferArtwork"] = deferBackgroundWork();
    document["webDiagnostics"] = bool(diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS);
    document["sdPlayback"] = sdPlaybackActive;
    document["sdPaused"] = sdPaused;
    document["sdContentsVersion"] = sdContentsVersion;
    document["sdState"] = sdStateName();
    document["sdMounted"] = sdCardReady;
    document["sdGeneration"] = sdGeneration;
    document["sdIndexing"] = sdIndexing;
    document["sdSpiMHz"] = sdSpiMHz;
    document["sdCardBytes"] = sdCardBytes;
    document["sdCanEject"] = sdCardReady && !sdSuspect && !sdUpload.id &&
        update.state != FirmwareUpdateState::Installing;
    char cardKey[24];
    if (sdIdentity) snprintf(cardKey, sizeof(cardKey), "cid-%016llx", sdIdentity);
    else snprintf(cardKey, sizeof(cardKey), "mount-%08lx", (unsigned long)sdGeneration);
    document["sdCardKey"] = sdCardReady ? cardKey : "";
    document["sdNavigating"] = sdNavigationPending();
    document["sdSelectionCleared"] = sdSelectionCleared();
    document["canStartPlayback"] = playerCanStart();
    document["canNavigate"] = canNavigatePlayback();
    document["canStop"] = canStopPlayback();
    document["sdWriteAvailable"] = canWriteSdCard();
    document["stationWriteAvailable"] = !stationImportPending && canWriteStationFlash() &&
        update.state != FirmwareUpdateState::Installing;
    if (sdPlaybackActive) {
        document["sdPlaybackPath"] = sdPlaybackPath;
        document["sdPlaybackId"] = sdPlaybackId;
        document["durationSeconds"] = sdTrackDuration();
        document["elapsedSeconds"] = sdPlaybackOffset + playbackState.elapsed;
        document["seekable"] = sdTrackCanSeek();
        document["sampleRate"] = playbackState.sampleRate;
        document["sourceSampleRate"] = sdPcmFormat.sampleRate;
        document["sourceBitDepth"] = sdPcmFormat.bitDepth;
        if (const auto* icon = pcmBadge(sdPcmFormat.sampleRate, 0)) {
            document["sourceSampleRateIcon"] = icon->name;
        }
        if (const auto* icon = pcmBadge(0, sdPcmFormat.bitDepth)) {
            document["sourceBitDepthIcon"] = icon->name;
        }
    }
    document["sdArtworkAvailable"] =
        sdPlaybackActive && bool(sdArtwork);
    document["sdArtworkVersion"] = sdArtworkVersion;
    document["stopped"] = radioPlaybackStopped;
    if (stationUnavailable())
        document["stationUnavailable"] = true;
    document["muted"] = playbackState.muted;
    document["volume"] = playbackState.volume;
    document["volumeMax"] = playbackState.volumeSteps;
    document["wifiConnected"] = wifiConnected;
    document["firmwareUpdateState"] =
        update.state == FirmwareUpdateState::Installing ? "installing" :
        update.state == FirmwareUpdateState::Failed ? "failed" : "idle";
    document["firmwareUpdateProgress"] = update.progress;
    document["firmwareUpdateMessage"] =
        update.state == FirmwareUpdateState::Installing || update.state == FirmwareUpdateState::Failed
            ? update.message : "";
    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handleGetAudioBadge() {
    const String name = radioWebServer.hasArg("codec")
        ? "codec-" + radioWebServer.arg("codec") : radioWebServer.arg("name");
    for (const auto* badge : AUDIO_BADGES) {
        if (name == badge->name) {
            radioWebServer.sendHeader("Cache-Control", "public, max-age=86400");
            radioWebServer.send_P(200, "image/png",
                                  reinterpret_cast<const char*>(badge->png), badge->pngSize);
            return;
        }
    }
    sendJsonError(404, "Audio badge not found");
}

void handlePlayerControl() {
    if (rejectDuringFirmwareInstall()) return;
    if (wifiAPActive || !wifiCredentialsConfigured) {
        sendJsonError(409, "Player controls are unavailable during Wi-Fi setup");
        return;
    }

    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, radioWebServer.arg("plain"));
    if (error || !document["action"].is<const char*>()) {
        sendJsonError(400, "Expected a player action");
        return;
    }

    const char* action = document["action"];
    const bool changeStation = !strcmp(action, "previousStation") || !strcmp(action, "nextStation");
    const bool trackCommand = !strcmp(action, "pause") || !strcmp(action, "resume") ||
        !strcmp(action, "seek") || !strcmp(action, "next") || !strcmp(action, "previous") ||
        (!strcmp(action, "stop") && (sdPlaybackActive || document["sdPlaybackId"].is<uint32_t>()));
    if (trackCommand && (!sdPlaybackActive || sdSuspect ||
        document["sdGeneration"].as<uint32_t>() != sdGeneration ||
        document["sdPlaybackId"].as<uint32_t>() != sdPlaybackId)) {
        sendJsonError(409, "The SD card or track has changed");
        return;
    }
    if (strcmp(action, "select") == 0) {
        const uint32_t stationId = document["id"] | 0U;
        const int stationIndex = stationId ? findStationIndex(stationId) : -1;
        if (stationIndex < 0) {
            sendJsonError(404, "Radio station not found");
            return;
        }
        selectRadio(static_cast<size_t>(stationIndex));
    } else if (strcmp(action, "play") == 0) {
        if (!playerCanStart()) {
            sendJsonError(409, "Playback is already active");
            return;
        }
        const size_t stationIndex = requestedStationIndex < radioStationCount
            ? requestedStationIndex
            : 0;
        if (!radioStationCount) {
            sendJsonError(409, "No radio stations are configured");
            return;
        }
        radioPlaybackStopped = false;
        selectRadio(stationIndex);
    } else if (changeStation) {
        if (!canNavigatePlayback() || sdPlaybackActive || !document["stationId"].is<uint32_t>() ||
            document["stationId"].as<uint32_t>() !=
            (visibleStationIndex() == NO_STATION ? 0U : radioStations[visibleStationIndex()].id)) {
            sendJsonError(409, "The radio selection has changed");
            return;
        }
        navigatePlayback(!strcmp(action, "nextStation") ? 1 : -1);
    } else if (strcmp(action, "previous") == 0 || strcmp(action, "next") == 0) {
        if (!sdPlaybackActive || document["sdPlaybackId"].as<uint32_t>() != sdPlaybackId) {
            sendJsonError(409, "The SD track has changed");
            return;
        }
        navigatePlayback(strcmp(action, "next") == 0 ? 1 : -1);
    } else if (strcmp(action, "stop") == 0) {
        if (canStopPlayback()) stopPlayback();
    } else if (strcmp(action, "pause") == 0 || strcmp(action, "resume") == 0) {
        if (!setSdPaused(strcmp(action, "pause") == 0)) {
            sendJsonError(409, "No SD track is ready");
            return;
        }
    } else if (strcmp(action, "seek") == 0) {
        if (!document["seconds"].is<uint32_t>() ||
            !document["sdPlaybackId"].is<uint32_t>()) {
            sendJsonError(400, "Expected a track ID and a position in seconds");
            return;
        }
        if (!sdTrackCanSeek() || document["sdPlaybackId"].as<uint32_t>() != sdPlaybackId) {
            sendJsonError(409, "The current SD track is not ready for seeking");
            return;
        }
        const uint32_t duration = sdTrackDuration();
        const uint32_t seconds = document["seconds"].as<uint32_t>();
        if (seconds >= duration) {
            sendJsonError(400, "Position is outside the track");
            return;
        }
        if (sdAlacPlayback) {
            const char* error = nullptr;
            bool accepted = false;
            runPlayerCommand([&](Audio& audio) {
                accepted = connectAlacSd(audio, sdPlaybackPath, false, error, seconds);
                if (accepted) startLocalMonitoring(true);
            });
            if (!accepted) {
                sendJsonError(409, error ? error : "Could not seek in the ALAC track");
                return;
            }
            sdPlaybackOffset = seconds;
            sdPlaybackStartedAt = millis();
        } else {
            // The library multiplies its bitrate and seconds as 32-bit values.
            const uint32_t bitrate = playbackState.bitrate;
            bool accepted = false;
            runPlayerCommand([&](Audio& audio) {
                accepted = seconds <= UINT16_MAX && uint64_t(bitrate) * seconds <= UINT32_MAX
                    ? audio.setAudioPlayTime(seconds)
                    : audio.setAudioFilePosition(uint64_t(audio.getFileSize()) * seconds / duration);
                if (accepted) startLocalMonitoring(false);
            });
            if (!accepted) {
                sendJsonError(409, "Could not seek in this SD track");
                return;
            }
        }
    } else if (strcmp(action, "mute") == 0) {
        if (!document["muted"].is<bool>()) {
            sendJsonError(400, "Expected a muted boolean");
            return;
        }
        setPlayerMute(document["muted"].as<bool>());
    } else if (strcmp(action, "volume") == 0) {
        if (!document["volume"].is<uint8_t>() ||
            document["volume"].as<uint8_t>() > playbackState.volumeSteps) {
            sendJsonError(400, "Volume must be an integer within the player range");
            return;
        }
        setPlayerVolume(document["volume"].as<uint8_t>());
    } else {
        sendJsonError(400, "Unknown player action");
        return;
    }

    sendPlayerState();
}

bool deleteStationIcon(uint32_t stationId) {
    char path[32];
    makeStationIconPath(stationId, "jpg", path, sizeof(path));
    if (LittleFS.exists(path) && !LittleFS.remove(path)) return false;
    makeStationIconPath(stationId, "png", path, sizeof(path));
    if (LittleFS.exists(path) && !LittleFS.remove(path)) return false;
    const int index = findStationIndex(stationId);
    if (index >= 0) {
        radioStations[index].iconExtension = nullptr;
        radioStations[index].iconVersion = 0;
        stationListVersion = nextRadioRevision();
    }
    return true;
}

bool validateStationList(JsonArrayConst array, RadioStation* stagedRadioStations,
                         size_t& stagedCount, uint32_t& candidateNextId) {
    if (array.size() > MAX_RADIO_STATIONS) {
        sendJsonError(400, "The maximum is 64 stations");
        return false;
    }

    if (array.size() && !stagedRadioStations) {
        sendJsonError(503, "Not enough memory to stage the station list");
        return false;
    }
    stagedCount = 0;
    candidateNextId = nextRadioStationId;
    for (JsonObjectConst item : array) {
        const char* name = item["name"] | "";
        const char* url = item["url"] | "";
        uint32_t id = item["id"] | 0U;
        const JsonVariantConst volumeValue = item["volume"];
        if (!volumeValue.isNull() &&
            (!volumeValue.is<uint8_t>() ||
             volumeValue.as<uint8_t>() > MAX_STATION_VOLUME)) {
            sendJsonError(400, "Station volume must be an integer within the player range");
            return false;
        }
        if (!name[0] || strlen(name) >= sizeof(stagedRadioStations[0].name)) {
            sendJsonError(400, "Station names must be 1-47 characters");
            return false;
        }
        if (!isValidStreamUrl(url) ||
            strlen(url) >= sizeof(stagedRadioStations[0].url)) {
            sendJsonError(400, "Stream URLs must start with http:// or https:// and be under 256 characters");
            return false;
        }

        const int existingIndex = findStationIndex(id);
        if (id != 0 && existingIndex < 0) {
            sendJsonError(400, "Unknown station ID; reload the page and retry");
            return false;
        }
        if (id == 0) {
            do {
                id = candidateNextId++;
                if (candidateNextId == 0) candidateNextId = 1;
            } while (id == 0 ||
                     findStationIndex(id) >= 0 ||
                     stationExistsIn(stagedRadioStations, stagedCount, id));
        }
        if (stationExistsIn(stagedRadioStations, stagedCount, id)) {
            sendJsonError(400, "Duplicate station ID");
            return false;
        }

        copyStation(stagedRadioStations[stagedCount], id, name, url);
        if (existingIndex >= 0) {
            stagedRadioStations[stagedCount].volume =
                radioStations[existingIndex].volume;
            stagedRadioStations[stagedCount].iconExtension = radioStations[existingIndex].iconExtension;
            stagedRadioStations[stagedCount].iconVersion = radioStations[existingIndex].iconVersion;
        }
        if (!volumeValue.isNull()) {
            stagedRadioStations[stagedCount].volume = volumeValue.as<uint8_t>();
        }
        ++stagedCount;
    }
    return true;

}

bool applyStationList(StationList stagedRadioStations, size_t stagedCount, uint32_t candidateNextId) {
    const uint32_t requestedId =
        radioStationCount && requestedStationIndex < radioStationCount
            ? radioStations[requestedStationIndex].id
            : 0;
    const uint32_t selectedId =
        selectedStationIndex >= 0 &&
        static_cast<size_t>(selectedStationIndex) < radioStationCount
            ? radioStations[selectedStationIndex].id
            : 0;
    char oldSelectedUrl[sizeof(radioStations[0].url)] = {};
    if (selectedId) {
        snprintf(oldSelectedUrl, sizeof(oldSelectedUrl), "%s",
                 radioStations[selectedStationIndex].url);
    }

    if (!persistRadioStations(stagedRadioStations.get(), stagedCount)) {
        return false;
    }
    stationVolumesDirty = false;

    for (size_t i = 0; i < radioStationCount; ++i) {
        if (!stationExistsIn(stagedRadioStations.get(), stagedCount,
                             radioStations[i].id)) {
            deleteStationIcon(radioStations[i].id);
        }
    }
    radioStations = std::move(stagedRadioStations);
    radioStationCount = stagedCount;
    stationListVersion = nextRadioRevision();
    nextRadioStationId = candidateNextId;

    int requestedIndex = requestedId ? findStationIndex(requestedId) : -1;
    requestedStationIndex = NO_STATION;
    if (requestedId && radioStationCount) {
        requestedStationIndex = requestedIndex >= 0
            ? static_cast<size_t>(requestedIndex) : 0;
    }

    int selectedIndex = selectedId ? findStationIndex(selectedId) : -1;
    if (selectedIndex < 0 ||
        strcmp(oldSelectedUrl, radioStations[selectedIndex].url) != 0) {
        resetCodecBadge();
        selectedStationIndex = -1;
        radioPlaybackScreenPending = true;
        radioStartup = {};
    } else {
        selectedStationIndex = selectedIndex;
    }

    if (radioStationCount == 0) {
        setRadioStatus("No radios configured");
    } else if (requestedStationIndex == NO_STATION && wifiConnected && audioInitialized) {
        setRadioStatus("Select a station");
    }

    invalidateMenuTileCache();
    menuFirstStation = min(menuFirstStation,
        radioStationCount > MENU_VISIBLE_STATIONS
            ? radioStationCount - MENU_VISIBLE_STATIONS
            : 0);
    if (currentScreen == SCREEN_MENU) {
        drawMenuScreen();
    } else if (currentScreen == SCREEN_MAIN) {
        if (radioIsPlaying()) drawMainScreen();
        else drawMenuScreen();
    }
    return true;
}

void handleSaveRadioStations() {
    if (rejectDuringFirmwareInstall()) return;
    if (stationImportPending) {
        sendJsonError(409, "A radio import is pending");
        return;
    }
    if (!canWriteStationFlash()) {
        sendJsonError(409, STATION_FLASH_BUSY);
        return;
    }
    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, radioWebServer.arg("plain"));
    JsonArrayConst array = document["stations"].as<JsonArrayConst>();
    if (error || array.isNull()) {
        sendJsonError(400, "Expected a stations array");
        return;
    }
    StationList staged = allocateStations(array.size() <= MAX_RADIO_STATIONS ? array.size() : 0);
    size_t count = 0;
    uint32_t nextId = 0;
    if (!validateStationList(array, staged.get(), count, nextId)) return;
    document.clear();
    if (!applyStationList(std::move(staged), count, nextId)) {
        sendJsonError(500, "Could not save station list to flash");
        return;
    }
    sendRadioStationList();
}

void handleGetStationIcon() {
    const uint32_t stationId =
        static_cast<uint32_t>(radioWebServer.arg("id").toInt());
    const int index = findStationIndex(stationId);
    if (index < 0) {
        sendJsonError(404, "Station or icon not found");
        return;
    }

    const auto& station = radioStations[index];
    if (!station.iconExtension) {
        sendJsonError(404, "Station has no uploaded icon");
        return;
    }

    char path[32];
    makeStationIconPath(station.id, station.iconExtension, path, sizeof(path));
    File file = LittleFS.open(path, "r");
    if (!file) {
        sendJsonError(404, "Icon file is missing");
        return;
    }
    const char* contentType = strstr(path, ".jpg")
        ? "image/jpeg"
        : "image/png";
    const bool currentVersion = radioWebServer.arg("v") == String(station.iconVersion);
    radioWebServer.sendHeader("Cache-Control", currentVersion
        ? "private, max-age=31536000, immutable" : "no-store");

    sendPlaybackArtwork(file, contentType);
}

void refreshStationArtwork(size_t index) {
    const size_t slot = index % MENU_TILE_CACHE_SIZE;
    const bool cached = menuTileStationIndices[slot] == static_cast<int>(index);
    if (cached) menuTileStationIndices[slot] = -1;
    if (currentScreen == SCREEN_MENU && (!menuTileCacheReady || cached)) {
        drawMenuCarousel();
    } else if (currentScreen == SCREEN_MAIN && !sdPlaybackActive &&
               requestedStationIndex == index) {
        drawMainScreen();
    }
}

void handleDeleteStationIcon() {
    if (rejectDuringFirmwareInstall()) return;
    if (stationImportPending) {
        sendJsonError(409, "A radio import is pending");
        return;
    }
    if (!canWriteStationFlash()) {
        sendJsonError(409, STATION_FLASH_BUSY);
        return;
    }
    const long idValue = radioWebServer.arg("id").toInt();
    if (idValue <= 0) {
        sendJsonError(400, "Invalid station ID");
        return;
    }
    const uint32_t stationId = static_cast<uint32_t>(idValue);
    const int index = findStationIndex(stationId);
    if (index < 0) {
        sendJsonError(404, "Station not found");
        return;
    }
    if (!deleteStationIcon(stationId)) {
        sendJsonError(500, "Could not remove station artwork from flash");
        return;
    }
    refreshStationArtwork(index);
    radioWebServer.send(200, "application/json", "{\"ok\":true}");
}

void setIconUploadError(const char* message) {
    radioIconUploadFailed = true;
    radioIconUploadError = message;
    if (radioIconUploadFile) radioIconUploadFile.close();
    LittleFS.remove("/radio_upload.tmp");
}

bool commitStationIcon(uint32_t stationId, bool isJpeg) {
    char newPath[32];
    makeStationIconPath(stationId,
                        isJpeg ? "jpg" : "png",
                        newPath, sizeof(newPath));
    char oldPath[32];
    char backupPath[32];
    const bool hadOldIcon =
        findStationIconPath(stationId,
                            oldPath, sizeof(oldPath));
    snprintf(backupPath, sizeof(backupPath), "/radio_%lu.bak",
             static_cast<unsigned long>(stationId));
    // Same-format replacements (including the optimizer) use one atomic rename.
    const bool changingFormat = hadOldIcon && strcmp(oldPath, newPath) != 0;
    if (changingFormat && !LittleFS.rename(oldPath, backupPath)) {
        return false;
    }
    if (!LittleFS.rename("/radio_upload.tmp", newPath)) {
        if (changingFormat) LittleFS.rename(backupPath, oldPath);
        return false;
    }
    if (changingFormat) LittleFS.remove(backupPath);
    auto& station = radioStations[findStationIndex(stationId)];
    station.iconExtension = isJpeg ? "jpg" : "png";
    station.iconVersion = nextRadioRevision();
    stationListVersion = station.iconVersion;
    recordSerialDiagnostic("[Web] Saved icon for station ID %lu\n",
                  static_cast<unsigned long>(stationId));
    return true;
}

void handleRadioIconUpload() {
    HTTPUpload& upload = radioWebServer.upload();
    if (upload.status == UPLOAD_FILE_START) {
        radioIconUploadBusy = stationImportPending || !canWriteStationFlash();
        radioIconUploadStarted = false;
        if (radioIconUploadBusy) return;
        if (radioIconUploadFile) radioIconUploadFile.close();
        LittleFS.remove("/radio_upload.tmp");
        radioIconUploadStarted = true;
        radioIconUploadFailed = false;
        radioIconUploadError = "";
        radioIconUploadBytes = 0;
        const long idValue = radioWebServer.arg("id").toInt();
        radioIconUploadStationId =
            idValue > 0 ? static_cast<uint32_t>(idValue) : 0;
        const int index = findStationIndex(radioIconUploadStationId);
        if (index < 0) {
            setIconUploadError("Save the station before uploading its icon");
            return;
        }
        if (radioWebServer.hasArg("ifVersion") &&
            radioWebServer.arg("ifVersion") != String(radioStations[index].iconVersion)) {
            setIconUploadError("The icon changed. Reload settings to optimize the current icon.");
            return;
        }
        radioIconUploadFile = LittleFS.open("/radio_upload.tmp", "w");
        if (!radioIconUploadFile) {
            setIconUploadError("Could not create temporary upload file");
        }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (radioIconUploadBusy || radioIconUploadFailed) return;
        if (upload.currentSize > MAX_RADIO_ICON_BYTES - radioIconUploadBytes) {
            setIconUploadError("Icon exceeds the 256 KB limit");
            return;
        }
        if (radioIconUploadFile.write(upload.buf, upload.currentSize) !=
            upload.currentSize) {
            setIconUploadError("Could not write icon to flash");
            return;
        }
        radioIconUploadBytes += upload.currentSize;
    } else if (upload.status == UPLOAD_FILE_END) {
        if (radioIconUploadBusy || radioIconUploadFailed) return;
        if (radioIconUploadFile) radioIconUploadFile.close();

        bool isJpeg = false;
        bool isPng = false;
        if (!radioIconUploadBytes ||
            !readImageSignature("/radio_upload.tmp", isJpeg, isPng)) {
            setIconUploadError("Upload must be a JPEG or PNG image");
            return;
        }

        if (!commitStationIcon(radioIconUploadStationId, isJpeg)) {
            setIconUploadError("Could not save uploaded icon");
        }
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        if (radioIconUploadBusy) return;
        setIconUploadError("Icon upload was interrupted");
    }
}

void handleRadioIconUploadComplete() {
    if (radioIconUploadBusy) {
        radioIconUploadBusy = false;
        sendJsonError(409, STATION_FLASH_BUSY);
        return;
    }
    if (radioIconUploadFile) radioIconUploadFile.close();
    if (!radioIconUploadStarted) {
        sendJsonError(400, "No icon file was uploaded");
    } else if (radioIconUploadFailed) {
        sendJsonError(400, radioIconUploadError.c_str());
    } else if (!radioIconUploadBytes) {
        sendJsonError(400, "No icon file was uploaded");
    } else {
        const int index = findStationIndex(radioIconUploadStationId);
        const auto& station = radioStations[index];
        String response = "{\"ok\":true,\"iconVersion\":" + String(station.iconVersion) + "}";
        radioWebServer.send(200, "application/json", response);
        refreshStationArtwork(index);
    }
    radioIconUploadStarted = false;
    radioIconUploadBytes = 0;
}

namespace {
constexpr size_t MAX_STATION_IMPORT_BYTES = 6 * 1024 * 1024;
constexpr size_t STATION_IMPORT_PSRAM_RESERVE = 1024 * 1024;

struct ImportArtwork {
    uint32_t stationId;
    size_t offset;
    size_t size;
    bool remove;
    bool jpeg;
};

std::unique_ptr<uint8_t, decltype(&free)> stationImportData(nullptr, &free);
std::unique_ptr<RadioStation, decltype(&free)> stationImportList(nullptr, &free);
ImportArtwork stationImportArtwork[MAX_RADIO_STATIONS];
size_t stationImportSize = 0;
size_t stationImportReceived = 0;
size_t stationImportCount = 0;
size_t stationImportNextArtwork = 0;
uint32_t stationImportNextId = 0;
bool stationImportUploadComplete = false;
const char* stationImportUploadError = nullptr;
const char* stationImportError = nullptr;
bool stationImportSaved = false;
}

void receiveStationImport() {
    HTTPUpload& upload = radioWebServer.upload();
    if (upload.status == UPLOAD_FILE_START) {
        stationImportUploadError = nullptr;
        stationImportUploadComplete = false;
        if (stationImportPending) {
            stationImportUploadError = "A radio import is already pending";
            return;
        }
        stationImportData.reset();
        stationImportReceived = 0;
        const String byteCount = radioWebServer.arg("bytes");
        const long size = byteCount.toInt();
        if (size <= 4 || size > static_cast<long>(MAX_STATION_IMPORT_BYTES)) {
            stationImportUploadError = "Invalid radio import size";
            return;
        }
        stationImportSize = size;
        const size_t freePsram = ESP.getFreePsram();
        if (freePsram > STATION_IMPORT_PSRAM_RESERVE &&
            stationImportSize <= freePsram - STATION_IMPORT_PSRAM_RESERVE) {
            stationImportData.reset(static_cast<uint8_t*>(ps_malloc(stationImportSize)));
        }
        if (!stationImportData) stationImportUploadError = "Not enough free PSRAM to stage this import";
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        if (!stationImportPending) stationImportData.reset();
    } else if (stationImportUploadError || !stationImportData) {
        return;
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (upload.currentSize > stationImportSize - stationImportReceived) {
            stationImportUploadError = "Radio import is larger than declared";
            stationImportData.reset();
            return;
        }
        memcpy(stationImportData.get() + stationImportReceived, upload.buf, upload.currentSize);
        stationImportReceived += upload.currentSize;
    } else if (upload.status == UPLOAD_FILE_END) {
        stationImportUploadComplete = stationImportReceived == stationImportSize;
    }
}

void finishReceivingStationImport() {
    if (stationImportPending) {
        sendJsonError(409, "A radio import is already pending");
        return;
    }
    auto data = std::move(stationImportData);
    if (rejectDuringFirmwareInstall()) return;
    if (stationImportUploadError || !data || !stationImportUploadComplete) {
        sendJsonError(400, stationImportUploadError ? stationImportUploadError : "Incomplete radio import");
        return;
    }
    const uint32_t manifestSize = readLittleEndian32(data.get());
    if (!manifestSize || manifestSize > 32768 || manifestSize > stationImportSize - 4) {
        sendJsonError(400, "Invalid radio import manifest size");
        return;
    }
    JsonDocument manifest;
    const auto error = deserializeJson(manifest, static_cast<const uint8_t*>(data.get() + 4), manifestSize);
    const JsonArrayConst stations = manifest["stations"].as<JsonArrayConst>();
    if (error || stations.isNull() || stations.size() > MAX_RADIO_STATIONS) {
        sendJsonError(400, "Invalid radio import station list");
        return;
    }
    std::unique_ptr<RadioStation, decltype(&free)> list(
        stations.size() ? static_cast<RadioStation*>(ps_malloc(stations.size() * sizeof(RadioStation))) : nullptr,
        &free);
    if (list) {
        for (size_t i = 0; i < stations.size(); ++i) new (list.get() + i) RadioStation{};
    }
    if (!validateStationList(stations, list.get(), stationImportCount, stationImportNextId)) return;

    size_t offset = 4 + manifestSize;
    for (size_t i = 0; i < stationImportCount; ++i) {
        const JsonVariantConst length = stations[i]["artworkBytes"];
        const int32_t bytes = length | -1;
        bool jpeg = false;
        if (!length.is<int32_t>() || bytes < -1 || bytes > static_cast<int32_t>(MAX_RADIO_ICON_BYTES) ||
            (bytes > 0 && (static_cast<size_t>(bytes) > stationImportSize - offset ||
                          !readImageSignature(data.get() + offset, bytes, jpeg)))) {
            sendJsonError(400, "Invalid radio import artwork");
            return;
        }
        const size_t size = bytes > 0 ? static_cast<size_t>(bytes) : 0;
        stationImportArtwork[i] = {list.get()[i].id, offset, size, bytes == 0, jpeg};
        offset += size;
    }
    if (offset != stationImportSize) {
        sendJsonError(400, "Unexpected data after radio import");
        return;
    }
    stationImportData = std::move(data);
    stationImportList = std::move(list);
    stationImportNextArtwork = 0;
    stationImportSaved = false;
    stationImportError = nullptr;
    stationImportPending = true;
    radioWebServer.send(202, "application/json", "{\"state\":\"staged\"}");
}

void sendStationImportStatus() {
    JsonDocument response;
    response["state"] = stationImportPending ? "staged" : stationImportError ? "failed" :
        stationImportSaved ? "saved" : "none";
    if (stationImportError) response["error"] = stationImportError;
    String payload;
    serializeJson(response, payload);
    radioWebServer.sendHeader("Cache-Control", "no-store");
    radioWebServer.send(200, "application/json", payload);
}

void releaseStationImport(const char* error = nullptr) {
    stationImportError = error;
    stationImportPending = false;
    stationImportList.reset();
    stationImportData.reset();
}

void updateStationImport() {
    if (!stationImportPending || !canWriteStationFlash()) return;
    if (!stationImportSaved) {
        StationList stations = allocateStations(stationImportCount);
        if (stationImportCount && !stations) {
            releaseStationImport("Not enough memory to activate the staged station list");
            return;
        }
        for (size_t i = 0; i < stationImportCount; ++i) stations[i] = stationImportList.get()[i];
        if (!applyStationList(std::move(stations), stationImportCount, stationImportNextId)) {
            releaseStationImport("Could not save the station list to flash");
            return;
        }
        stationImportSaved = true;
        stationImportList.reset();
        return;
    }
    while (stationImportNextArtwork < stationImportCount) {
        const auto& artwork = stationImportArtwork[stationImportNextArtwork++];
        if (!artwork.size && !artwork.remove) continue;
        bool saved = false;
        if (artwork.remove) {
            saved = deleteStationIcon(artwork.stationId);
        } else {
            File file = LittleFS.open("/radio_upload.tmp", "w");
            if (file) {
                saved = file.write(stationImportData.get() + artwork.offset, artwork.size) == artwork.size;
                file.close();
            }
            saved = saved && commitStationIcon(artwork.stationId, artwork.jpeg);
            if (!saved) LittleFS.remove("/radio_upload.tmp");
        }
        if (!saved) {
            releaseStationImport("Station list saved, but an artwork update failed");
            return;
        }
        const int index = findStationIndex(artwork.stationId);
        if (index >= 0) refreshStationArtwork(index);
        return;
    }
    releaseStationImport();
}

bool isValidWiFiPassword(const char* password) {
    const size_t length = strlen(password);
    if (length == 0 || (length >= 8 && length <= 63)) return true;
    if (length != 64) return false;
    for (size_t i = 0; i < length; ++i) {
        const char c = password[i];
        if (!((c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

bool isValidDeviceHostname(const char* hostname) {
    const size_t length = strlen(hostname);
    if (length == 0 || length > 31 ||
        hostname[0] == '-' || hostname[length - 1] == '-') {
        return false;
    }

    for (size_t i = 0; i < length; ++i) {
        const char c = hostname[i];
        if (!((c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') ||
              c == '-')) {
            return false;
        }
    }
    return true;
}

bool isValidNtpServer(const char* server) {
    const size_t length = strlen(server);
    if (length == 0) return true;
    if (length > NTP_SERVER_MAX_LENGTH) return false;

    size_t labelLength = 0;
    bool labelStartsWithHyphen = false;
    char previous = '\0';
    for (size_t i = 0; i <= length; ++i) {
        const char c = server[i];
        if (c == '.' || c == '\0') {
            if (labelLength == 0 || labelStartsWithHyphen ||
                previous == '-') {
                return false;
            }
            labelLength = 0;
            labelStartsWithHyphen = false;
            previous = '\0';
            continue;
        }

        const bool alphanumeric =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9');
        if (!alphanumeric && c != '-') return false;
        if (labelLength == 0) labelStartsWithHyphen = c == '-';
        if (++labelLength > 63) return false;
        previous = c;
    }
    return true;
}

const TimeZoneOption* findTimeZoneOption(const char* posixRule) {
    for (size_t i = 0; i < TIME_ZONE_OPTION_COUNT; ++i) {
        if (strcmp(TIME_ZONE_OPTIONS[i].posixRule, posixRule) == 0) {
            return &TIME_ZONE_OPTIONS[i];
        }
    }
    return nullptr;
}

const char* getConfiguredTimeZone() {
    return configuredTimeZone[0] ? configuredTimeZone : TZ_INFO;
}

void stopNetworkClock() {
    if (!networkClockActive) return;
    esp_sntp_stop();
    networkClockActive = false;
}

void updateNetworkClock(bool settingsChanged = false) {
    // A cached connection flag or a setup hotspot address is insufficient.
    // Check live station state here as Settings can run between Wi-Fi polls.
    if (wifiAPActive || !wifiCredentialsConfigured || !wifiConnected ||
        !stationHasIp.load() || WiFi.status() != WL_CONNECTED || WiFi.localIP() == IPAddress()) {
        stopNetworkClock();
        return;
    }
    if (networkClockActive && !settingsChanged) return;

    configTzTime(getConfiguredTimeZone(), ntpServers && ntpServers[0][0] ? ntpServers[0] : "pool.ntp.org");
    activeNtpServers = ntpServers;
    networkClockActive = true;
}

void loadTimeSettings() {
    // Both banks live until reboot, including across edits while disconnected.
    ntpServerLists = static_cast<NtpServerList*>(heap_caps_calloc_prefer(
        2, sizeof(NtpServerList), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!ntpServerLists) {
        recordSerialDiagnostic("[NTP] No memory for server settings; using pool.ntp.org");
        return;
    }
    ntpServers = ntpServerLists[0];
    snprintf(ntpServers[0], sizeof(ntpServers[0]), "%s", "pool.ntp.org");

    Preferences preferences;
    if (!preferences.begin("radio-time", true)) {
        recordSerialDiagnostic("[NTP] Could not open time settings; using defaults");
        return;
    }
    const String stored = preferences.getString("config", "");
    preferences.end();
    if (stored.isEmpty()) return;

    JsonDocument document;
    if (deserializeJson(document, stored)) {
        recordSerialDiagnostic("[NTP] Saved time settings are invalid; using defaults");
        return;
    }

    JsonArrayConst servers = document["servers"].as<JsonArrayConst>();
    const char* timeZone = document["timezone"] | "";
    if ((servers.size() != 1 && servers.size() != 3) ||
        !findTimeZoneOption(timeZone)) {
        recordSerialDiagnostic("[NTP] Saved time settings are invalid; using defaults");
        return;
    }

    // Older devices stored three entries, sometimes with a blank first field.
    for (JsonVariantConst entry : servers) {
        const char* server = entry | "";
        if (!server[0] || !isValidNtpServer(server)) continue;
        strlcpy(ntpServers[0], server, sizeof(ntpServers[0]));
        break;
    }
    snprintf(configuredTimeZone, sizeof(configuredTimeZone), "%s", timeZone);
}

void loadDeviceHostname() {
    Preferences preferences;
    if (!preferences.begin("radio-wifi", true)) {
        recordSerialDiagnostic("[WiFi] Could not open hostname storage; using default");
        return;
    }

    const String stored =
        preferences.getString("hostname", DEFAULT_DEVICE_HOSTNAME);
    preferences.end();
    if (!isValidDeviceHostname(stored.c_str())) {
        recordSerialDiagnostic("[WiFi] Saved hostname is invalid; using default");
        return;
    }
    snprintf(deviceHostname, sizeof(deviceHostname), "%s", stored.c_str());
}

bool storeDeviceHostname(const char* hostname) {
    Preferences preferences;
    if (!preferences.begin("radio-wifi", false)) {
        recordSerialDiagnostic("[WiFi] Could not open hostname storage");
        return false;
    }
    const bool saved = preferences.putString("hostname", hostname) > 0;
    preferences.end();
    if (!saved) recordSerialDiagnostic("[WiFi] Could not save hostname");
    return saved;
}

bool loadSavedWiFiCredentials() {
    Preferences preferences;
    if (!preferences.begin("radio-wifi", true)) {
        recordSerialDiagnostic("[WiFi] Could not open credential storage");
        return false;
    }

    const String stored = preferences.getString("credentials", "");
    preferences.end();
    if (stored.isEmpty()) return false;

    JsonDocument document;
    if (deserializeJson(document, stored)) {
        recordSerialDiagnostic("[WiFi] Saved credentials are invalid");
        return false;
    }

    const char* ssid = document["ssid"] | "";
    const char* password = document["password"] | "";
    const size_t passwordLength = strlen(password);
    if (!ssid[0] || strlen(ssid) > 32 ||
        passwordLength > 64 || !isValidWiFiPassword(password)) {
        recordSerialDiagnostic("[WiFi] Saved credentials have invalid lengths");
        return false;
    }

    snprintf(configuredWiFiSSID, sizeof(configuredWiFiSSID), "%s", ssid);
    snprintf(configuredWiFiPassword, sizeof(configuredWiFiPassword),
             "%s", password);
    wifiCredentialsConfigured = true;
    return true;
}

bool storeWiFiCredentials(const char* ssid, const char* password) {
    JsonDocument document;
    document["ssid"] = ssid;
    document["password"] = password;
    String serialized;
    if (document.overflowed() ||
        serializeJson(document, serialized) != measureJson(document)) return false;

    Preferences preferences;
    if (!preferences.begin("radio-wifi", false)) return false;
    const bool saved = preferences.putUChar(DIAGNOSTICS_OUTPUTS_KEY, 0) == sizeof(uint8_t) &&
        preferences.putString("credentials", serialized) == serialized.length();
    preferences.end();
    return saved;
}

bool scanNearbyWiFiNetworks() {
    nearbyWiFiNetworkCount = 0;
    nearbyWiFiScanComplete = false;
    // Only a boot into provisioning needs a network list.
    if (!nearbyWiFiNetworks) {
        nearbyWiFiNetworks = static_cast<NearbyWiFiNetwork*>(ps_calloc(
            MAX_NEARBY_WIFI_NETWORKS, sizeof(NearbyWiFiNetwork)));
        if (!nearbyWiFiNetworks) {
            recordSerialDiagnostic("[WiFi] No PSRAM for nearby networks");
            return false;
        }
    }
    WiFi.mode(WIFI_STA);

    recordSerialDiagnostic("[WiFi] Scanning nearby networks before setup hotspot");
    const int16_t found = WiFi.scanNetworks(false, true);
    if (found < 0) {
        WiFi.scanDelete();
        recordSerialDiagnostic("[WiFi] Startup network scan failed: %d\n", found);
        return false;
    }

    for (int16_t i = 0; i < found; ++i) {
        const String ssid = WiFi.SSID(i);
        if (ssid.isEmpty() || ssid.length() > 32) continue;

        const int32_t rssi = WiFi.RSSI(i);
        const bool open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
        size_t existing = 0;
        while (existing < nearbyWiFiNetworkCount &&
               ssid != nearbyWiFiNetworks[existing].ssid) {
            ++existing;
        }

        if (existing < nearbyWiFiNetworkCount) {
            if (rssi > nearbyWiFiNetworks[existing].rssi) {
                nearbyWiFiNetworks[existing].rssi = rssi;
                nearbyWiFiNetworks[existing].open = open;
            }
            continue;
        }
        if (nearbyWiFiNetworkCount >= MAX_NEARBY_WIFI_NETWORKS) continue;

        NearbyWiFiNetwork& network =
            nearbyWiFiNetworks[nearbyWiFiNetworkCount++];
        snprintf(network.ssid, sizeof(network.ssid), "%s", ssid.c_str());
        network.rssi = rssi;
        network.open = open;
    }

    WiFi.scanDelete();
    nearbyWiFiScanComplete = true;
    recordSerialDiagnostic("[WiFi] Startup scan found %u networks\n",
                  static_cast<unsigned>(nearbyWiFiNetworkCount));
    return true;
}

bool startWiFiProvisioning() {
    stopNetworkClock();
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_AP);

    if (!WiFi.softAP(WIFI_SETUP_SSID)) {
        wifiAPActive = false;
        recordSerialDiagnostic("[WiFi] Could not start setup hotspot");
        setRadioStatus("Wi-Fi setup hotspot failed");
        if (currentScreen == SCREEN_WIFI_SETUP) drawWiFiSetupScreen();
        return false;
    }

    wifiAPActive = true;
    wifiDnsActive = wifiDnsServer.start(53, "*", WiFi.softAPIP());
    if (wifiDnsActive) {
        recordSerialDiagnostic("[WiFi] Captive portal DNS started");
    } else {
        recordSerialDiagnostic("[WiFi] Could not start captive portal DNS");
    }
    wifiProvisioningConnectPending = false;
    wifiProvisioningConnectInProgress = false;
    wifiProvisioningRestartAt = 0;
    wifiConnected = false;
    requestedStationIndex = NO_STATION;
    selectedStationIndex = -1;
    radioPlaybackScreenPending = false;
    streamStationName[0] = '\0';
    trackArtist[0] = '\0';
    trackTitle[0] = '\0';
    portENTER_CRITICAL(&audioInfoMux);
    pendingStationNameUpdate = false;
    pendingStreamTitleUpdate = false;
    portEXIT_CRITICAL(&audioInfoMux);
    if (audioInitialized) stopPlayerAudio();
    setRadioStatus("Wi-Fi setup mode");

    recordSerialDiagnostic("[WiFi] Setup hotspot: %s\n", WIFI_SETUP_SSID);
    recordSerialDiagnostic("[WiFi] Open http://%s/ to configure Wi-Fi\n",
                  WiFi.softAPIP().toString().c_str());
    if (currentScreen == SCREEN_WIFI_SETUP) drawWiFiSetupScreen();
    return true;
}

bool eraseSavedWiFiCredentials() {
    Preferences preferences;
    if (!preferences.begin("radio-wifi", false)) {
        recordSerialDiagnostic("[WiFi] Could not open credential storage to erase");
        return false;
    }

    const bool removed = !preferences.isKey("credentials") ||
                         preferences.remove("credentials");
    preferences.end();
    if (!removed) {
        recordSerialDiagnostic("[WiFi] Could not erase saved credentials");
        return false;
    }

    configuredWiFiSSID[0] = '\0';
    configuredWiFiPassword[0] = '\0';
    wifiCredentialsConfigured = false;
    diagnosticsOutputs.store(SETUP_DIAGNOSTICS, std::memory_order_relaxed);
    return true;
}

void handleWiFiProvisioningStatus() {
    JsonDocument document;
    document["provisioning"] = wifiAPActive;
    document["connecting"] = wifiProvisioningConnectPending ||
                             wifiProvisioningConnectInProgress;
    document["connected"] = wifiConnected;
    if (wifiProvisioningError) document["error"] = wifiProvisioningError;
    if (wifiConnected) {
        document["ip"] = WiFi.localIP().toString();
    }
    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handleWiFiScan() {
    if (!wifiAPActive) {
        sendJsonError(409, "Wi-Fi setup mode is not active");
        return;
    }
    if (!nearbyWiFiScanComplete) {
        sendJsonError(503, "Startup Wi-Fi scan did not complete; restart the device and retry");
        return;
    }

    JsonDocument document;
    JsonArray networks = document["networks"].to<JsonArray>();
    for (size_t i = 0; i < nearbyWiFiNetworkCount; ++i) {
        JsonObject network = networks.add<JsonObject>();
        network["ssid"] = nearbyWiFiNetworks[i].ssid;
        network["rssi"] = nearbyWiFiNetworks[i].rssi;
        network["open"] = nearbyWiFiNetworks[i].open;
    }

    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handleSaveWiFiCredentials() {
    if (rejectDuringFirmwareInstall()) return;
    if (!wifiAPActive) {
        sendJsonError(409, "Wi-Fi setup mode is not active");
        return;
    }
    if (wifiProvisioningConnectPending || wifiProvisioningConnectInProgress ||
        wifiProvisioningRestartAt) {
        sendJsonError(409, "A Wi-Fi connection attempt is already in progress");
        return;
    }

    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, radioWebServer.arg("plain"));
    if (error) {
        sendJsonError(400, "Expected Wi-Fi credentials in JSON");
        return;
    }

    const char* ssid = document["ssid"] | "";
    const char* password = document["password"] | "";
    const size_t ssidLength = strlen(ssid);
    if (!ssidLength || ssidLength > 32) {
        sendJsonError(400, "Network name must be 1-32 characters");
        return;
    }
    if (!isValidWiFiPassword(password)) {
        sendJsonError(400, "Password must be empty, 8-63 characters, or 64 hexadecimal characters");
        return;
    }
    wifiProvisioningError = nullptr;
    snprintf(pendingWiFiSSID, sizeof(pendingWiFiSSID), "%s", ssid);
    snprintf(pendingWiFiPassword, sizeof(pendingWiFiPassword), "%s", password);
    wifiProvisioningConnectPending = true;
    wifiProvisioningConnectAt = millis() + 1200;
    recordSerialDiagnostic("[WiFi] Testing network: %s\n", ssid);
    radioWebServer.send(200, "application/json", "{\"ok\":true}");
}

void sendDeviceHostname() {
    JsonDocument document;
    document["hostname"] = deviceHostname;
    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handleSaveDeviceHostname() {
    if (rejectDuringFirmwareInstall()) return;
    if (wifiAPActive) {
        sendJsonError(409, "Hostname changes are available in normal mode");
        return;
    }

    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, radioWebServer.arg("plain"));
    if (error) {
        sendJsonError(400, "Expected a hostname in JSON");
        return;
    }

    const char* hostname = document["hostname"] | "";
    if (!isValidDeviceHostname(hostname)) {
        sendJsonError(
            400,
            "Hostname must be 1-31 letters, numbers, or hyphens; it cannot start or end with a hyphen");
        return;
    }
    if (strcmp(hostname, deviceHostname) == 0) {
        radioWebServer.send(
            200, "application/json",
            "{\"ok\":true,\"unchanged\":true}");
        return;
    }
    if (!storeDeviceHostname(hostname)) {
        sendJsonError(500, "Could not save hostname");
        return;
    }

    snprintf(deviceHostname, sizeof(deviceHostname), "%s", hostname);
    deviceHostnameRestartAt = millis() + 1500;
    radioWebServer.send(
        200, "application/json",
        "{\"ok\":true,\"restarting\":true}");
}

namespace {
String preloadedTimeSettings;
}

void preloadTimeSettings() {
    preloadedTimeSettings = String();
    JsonDocument document;
    JsonArray servers = document["servers"].to<JsonArray>();
    for (size_t i = 0; i < NTP_SERVER_COUNT; ++i) {
        servers.add(ntpServers ? ntpServers[i] : (i ? "" : "pool.ntp.org"));
    }
    document["timezone"] = getConfiguredTimeZone();

    JsonArray timeZones = document["timezones"].to<JsonArray>();
    for (size_t i = 0; i < TIME_ZONE_OPTION_COUNT; ++i) {
        JsonObject option = timeZones.add<JsonObject>();
        option["label"] = TIME_ZONE_OPTIONS[i].label;
        option["value"] = TIME_ZONE_OPTIONS[i].posixRule;
    }

    if (document.overflowed()) return;
    const size_t length = measureJson(document);
    if (preloadedTimeSettings.reserve(length) &&
        serializeJson(document, preloadedTimeSettings) != length) {
        preloadedTimeSettings = String();
    }
}

// Send wall time in the radio's selected timezone, independent of the browser.
void sendRadioClock() {
    struct tm local;
    char stamp[20] = {};
    if (readLocalClock(local)) strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &local);
    radioWebServer.sendHeader("Cache-Control", "no-store");
    radioWebServer.send(200, "text/plain", stamp);
}

void sendTimeSettings() {
    if (preloadedTimeSettings.isEmpty()) preloadTimeSettings();
    if (preloadedTimeSettings.isEmpty()) {
        sendJsonError(503, "Could not prepare time settings");
        return;
    }
    radioWebServer.send(200, "application/json", preloadedTimeSettings);
}

// Probe the draft server independently. Never change the configured SNTP
// peer or system clock, even if the browser disconnects during the test.
struct TimeProbe {
    NtpServerName server = {};
    uint32_t id = 0;
    time_t utc = 0;
    const char* error = nullptr;
    std::atomic<bool> running{false};
};
TimeProbe timeProbe;

const char* queryTimeServer() {
    IPAddress address;
    if (!WiFi.hostByName(timeProbe.server, address) || address == IPAddress())
        return "Cannot resolve the NTP server";
    sockaddr_in peer = {};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(123);
    peer.sin_addr.s_addr = uint32_t(address);
    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return "No UDP socket available";
    timeval timeout = {6, 0};
    uint8_t request[48] = {0x23}; // NTPv4 client
    uint8_t reply[48] = {};
    // The server echoes this transmit field in its originate timestamp.
    esp_fill_random(request + 40, 8);
    const bool sent = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
        connect(fd, reinterpret_cast<sockaddr*>(&peer), sizeof(peer)) == 0 &&
        send(fd, request, sizeof(request), 0) == sizeof(request);
    const int received = sent ? recv(fd, reply, sizeof(reply), 0) : -1;
    close(fd);
    if (!sent) return "Could not send the NTP request";
    if (received < 0) return "No NTP reply. Check the server and network";
    if (received < 48 || (reply[0] & 7) != 4 || (reply[0] >> 6) == 3 ||
        !reply[1] || reply[1] > 15 || memcmp(reply + 24, request + 40, 8))
        return "Invalid or unsynchronized NTP reply";
    uint32_t seconds;
    memcpy(&seconds, reply + 40, sizeof(seconds));
    if (!seconds) return "Missing NTP timestamp";
    timeProbe.utc = uint32_t(ntohl(seconds) - 2208988800UL);
    return nullptr;
}

void timeProbeWorker(void*) {
    timeProbe.error = queryTimeServer();
    timeProbe.running.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

void sendTimeTest() {
    if (!timeProbe.id || (radioWebServer.method() == HTTP_GET &&
        radioWebServer.arg("id") != String(timeProbe.id))) {
        sendJsonError(409, "Test expired. Please try again.");
        return;
    }
    JsonDocument result;
    result["id"] = timeProbe.id;
    result["server"] = timeProbe.server;
    const bool pending = timeProbe.running.load(std::memory_order_acquire);
    result["pending"] = pending;
    if (!pending) {
        if (timeProbe.error) result["error"] = timeProbe.error;
        else result["time"] = timeProbe.utc;
    }
    String body;
    serializeJson(result, body);
    radioWebServer.sendHeader("Cache-Control", "no-store");
    radioWebServer.send(200, "application/json", body);
}

void startTimeTest() {
    if (rejectDuringFirmwareInstall()) return;
    if (wifiAPActive || !WiFi.isConnected()) {
        sendJsonError(409, "Connect the radio to Wi-Fi first");
        return;
    }
    if (timeProbe.running.load() || deferBackgroundWork() ||
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 32768) {
        sendJsonError(503, "Radio busy. Try again shortly.");
        return;
    }
    JsonDocument request;
    if (deserializeJson(request, radioWebServer.arg("plain"))) {
        sendJsonError(400, "Expected an NTP server");
        return;
    }
    const char* server = request["server"] | "";
    if (!*server || !isValidNtpServer(server)) {
        sendJsonError(400, "Enter a valid hostname or IPv4 address");
        return;
    }
    strlcpy(timeProbe.server, server, sizeof(timeProbe.server));
    ++timeProbe.id;
    timeProbe.running.store(true);
    if (xTaskCreatePinnedToCore(timeProbeWorker, "ntpTest", 4096, nullptr, 1, nullptr, 0) != pdPASS) {
        timeProbe.error = "Cannot start the NTP test";
        timeProbe.running.store(false);
        sendJsonError(503, timeProbe.error);
        return;
    }
    sendTimeTest();
}

void handleSaveTimeSettings() {
    if (!ntpServerLists) {
        sendJsonError(503, "No memory for NTP server settings");
        return;
    }
    if (rejectDuringFirmwareInstall()) return;
    if (wifiAPActive) {
        sendJsonError(409, "Time settings are available in normal mode");
        return;
    }

    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, radioWebServer.arg("plain"));
    if (error) {
        sendJsonError(400, "Expected NTP servers and a time zone in JSON");
        return;
    }

    JsonArrayConst servers = document["servers"].as<JsonArrayConst>();
    if (servers.isNull() || servers.size() != NTP_SERVER_COUNT) {
        sendJsonError(400, "One NTP server is required");
        return;
    }

    char requestedServers[NTP_SERVER_COUNT][NTP_SERVER_MAX_LENGTH + 1] = {};
    bool hasServer = false;
    for (size_t i = 0; i < NTP_SERVER_COUNT; ++i) {
        const char* server = servers[i] | "";
        if (!isValidNtpServer(server)) {
            sendJsonError(
                400,
                "Each NTP server must be a valid hostname or IPv4 address");
            return;
        }
        if (server[0]) hasServer = true;
        snprintf(requestedServers[i], sizeof(requestedServers[i]), "%s",
                 server);
    }
    if (!hasServer) {
        sendJsonError(400, "An NTP server is required");
        return;
    }

    const char* requestedTimeZone = document["timezone"] | "";
    const TimeZoneOption* timeZoneOption =
        findTimeZoneOption(requestedTimeZone);
    if (!timeZoneOption) {
        sendJsonError(400, "Select a supported time zone");
        return;
    }

    JsonDocument storedDocument;
    JsonArray storedServers = storedDocument["servers"].to<JsonArray>();
    for (size_t i = 0; i < NTP_SERVER_COUNT; ++i) {
        storedServers.add(requestedServers[i]);
    }
    storedDocument["timezone"] = timeZoneOption->posixRule;
    String storedSettings;
    serializeJson(storedDocument, storedSettings);

    Preferences preferences;
    if (!preferences.begin("radio-time", false)) {
        sendJsonError(500, "Could not open time settings storage");
        return;
    }
    const bool saved =
        preferences.putString("config", storedSettings) > 0;
    preferences.end();
    if (!saved) {
        sendJsonError(500, "Could not save time settings");
        return;
    }

    ntpServers = activeNtpServers == ntpServerLists[0] ? ntpServerLists[1] : ntpServerLists[0];
    memcpy(ntpServers, requestedServers, sizeof(requestedServers));
    snprintf(configuredTimeZone, sizeof(configuredTimeZone), "%s",
             timeZoneOption->posixRule);
    preloadTimeSettings();
    updateNetworkClock(true);
    recordSerialDiagnostic("[NTP] Time settings saved; %s",
        networkClockActive ? "synchronization requested" : "waiting for Wi-Fi");
    radioWebServer.send(200, "application/json", "{\"ok\":true}");
}

void sendDiagnosticsMetrics();
void sendDashboardMetrics();
void sendDashboardHistory();
void sampleIdleTasks();
void resetDashboardHistory();
void releaseUnusedDiagnostics(uint8_t outputs);

void sendDiagnosticsSettings() {
    const uint8_t outputs = diagnosticsOutputs.load(std::memory_order_relaxed);
    JsonDocument document;
    // Retain the existing API field for the serial setting.
    document["enabled"] = bool(outputs & SERIAL_DIAGNOSTICS);
    document["webEnabled"] = bool(outputs & WEB_DIAGNOSTICS);
    document["setup"] = !wifiCredentialsConfigured;
    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handleSaveDiagnosticsSettings() {
    if (rejectDuringFirmwareInstall()) return;
    if (!wifiCredentialsConfigured) {
        sendJsonError(409, "Diagnostics stay enabled during Wi-Fi setup");
        return;
    }
    JsonDocument document;
    if (deserializeJson(document, radioWebServer.arg("plain"))) {
        sendJsonError(400, "Expected a boolean diagnostics setting");
        return;
    }
    const bool serial = document["enabled"].is<bool>();
    const bool web = document["webEnabled"].is<bool>();
    const JsonObjectConst settings = document.as<JsonObjectConst>();
    if ((!serial && !web) || (!serial && !settings["enabled"].isUnbound()) ||
        (!web && !settings["webEnabled"].isUnbound())) {
        sendJsonError(400, "Expected a boolean diagnostics setting");
        return;
    }
    const uint8_t previous = diagnosticsOutputs.load(std::memory_order_relaxed);
    uint8_t outputs = previous;
    if (serial) outputs = (outputs & ~SERIAL_DIAGNOSTICS) |
        (document["enabled"].as<bool>() ? SERIAL_DIAGNOSTICS : 0);
    if (web) outputs = (outputs & ~WEB_DIAGNOSTICS) |
        (document["webEnabled"].as<bool>() ? WEB_DIAGNOSTICS : 0);
    if (outputs != previous) {
        Preferences preferences;
        if (!preferences.begin("radio-wifi", false) ||
            preferences.putUChar(DIAGNOSTICS_OUTPUTS_KEY, outputs) != sizeof(outputs)) {
            sendJsonError(500, "Could not save diagnostics settings");
            return;
        }
        diagnosticsOutputs.store(outputs, std::memory_order_relaxed);
        releaseUnusedDiagnostics(outputs);
        if (!(outputs & WEB_DIAGNOSTICS)) {
            resetDashboardHistory();
            portENTER_CRITICAL(&serialEventMux);
            webSequence = 0;
            portEXIT_CRITICAL(&serialEventMux);
        }
    }
    sendDiagnosticsSettings();
}

bool restoreStationList(const StationList& defaults, bool& artworkRemoved) {
    if (!persistRadioStations(defaults.get(), DEFAULT_RADIO_STATION_COUNT)) {
        return false;
    }
    stationVolumesDirty = false;
    for (size_t i = 0; i < radioStationCount; ++i) {
        if (!deleteStationIcon(radioStations[i].id)) artworkRemoved = false;
    }
    for (const auto& station : DEFAULT_RADIO_STATIONS) {
        if (!deleteStationIcon(station.id)) artworkRemoved = false;
    }
    return true;
}

void handleRadioMaintenance() {
    if (rejectDuringFirmwareInstall()) return;
    if (radioWebServer.header("X-Radio-Maintenance") != "1") {
        sendJsonError(403, "Maintenance requests must come from Settings");
        return;
    }
    if (wifiAPActive || !wifiCredentialsConfigured || deviceHostnameRestartAt) {
        sendJsonError(409, "Radio maintenance is unavailable right now");
        return;
    }
    expireSdUpload(millis());
    if (sdUpload.id) {
        sendJsonError(409, "Finish or cancel the SD upload before restarting");
        return;
    }
    JsonDocument request;
    if (deserializeJson(request, radioWebServer.arg("plain"))) {
        sendJsonError(400, "Expected a maintenance action");
        return;
    }
    const String action = request["action"] | "";
    const bool resetWiFi = action == "reset-wifi";
    const bool resetStations = action == "reset-stations";
    if (action != "restart" && !resetWiFi && !resetStations) {
        sendJsonError(400, "Unknown maintenance action");
        return;
    }
    StationList defaults;
    if (resetStations) {
        if (!radioIconCacheReady || !(defaults = createDefaultRadioStations())) {
            sendJsonError(503, "Could not prepare the factory station list");
            return;
        }
    }

    // The web confirmation explicitly requests a stop before any flash writes.
    if (audioInitialized) stopPlayerAudio();
    finishSdPlayback("Playback stopped for maintenance", false);
    selectedStationIndex = -1;

    bool artworkRemoved = true;
    if (resetWiFi && !eraseSavedWiFiCredentials()) {
        sendJsonError(500, "Could not erase the saved Wi-Fi credentials");
        return;
    }
    if (resetStations) {
        if (!restoreStationList(defaults, artworkRemoved)) {
            sendJsonError(500, "Could not save the factory station list");
            return;
        }
    }
    maintenanceRestartAt = millis() + 1000;
    radioWebServer.send(200, "application/json", artworkRemoved
        ? "{\"restarting\":true}" : "{\"restarting\":true,\"artworkCleanupFailed\":true}");
}

void startRadioWebServer() {
    const char* headers[] = {"Accept-Encoding", "X-SD-Write", "X-Radio-Maintenance"};
    radioWebServer.collectHeaders(headers, 3);
    radioWebServer.on("/", HTTP_GET, []() {
        const bool wifiSetup = wifiAPActive || !wifiCredentialsConfigured;
        sendRadioWebPage(radioWebServer,
                         wifiSetup ? RadioWebPage::WiFiSetup : RadioWebPage::Player);
    });
    radioWebServer.on("/diagnostics", HTTP_GET, []() {
        if (!(diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS)) {
            radioWebServer.sendHeader("Location", "/settings#diagnostics");
            radioWebServer.send(303);
            return;
        }
        sendRadioWebPage(radioWebServer, RadioWebPage::Diagnostics);
    });
    radioWebServer.on("/settings", HTTP_GET, []() {
        if (wifiAPActive || !wifiCredentialsConfigured) {
            sendRadioWebPage(radioWebServer, RadioWebPage::WiFiSetup);
            return;
        }
        sendRadioWebPage(radioWebServer, RadioWebPage::Settings);
    });
    radioWebServer.on("/sd", HTTP_GET, []() {
        if (wifiAPActive || !wifiCredentialsConfigured) {
            sendRadioWebPage(radioWebServer, RadioWebPage::WiFiSetup);
            return;
        }
        sendRadioWebPage(radioWebServer, RadioWebPage::Player);
    });
    radioWebServer.on("/api/wifi/status", HTTP_GET,
                      handleWiFiProvisioningStatus);
    radioWebServer.on("/api/wifi/scan", HTTP_GET, handleWiFiScan);
    radioWebServer.on("/api/wifi", HTTP_POST, handleSaveWiFiCredentials);
    radioWebServer.on("/api/updates", HTTP_GET, handleFirmwareUpdateStatus);
    radioWebServer.on("/api/updates/check", HTTP_POST, handleFirmwareUpdateCheck);
    radioWebServer.on("/api/updates/install", HTTP_POST, handleFirmwareUpdateInstall);
    radioWebServer.on("/api/hostname", HTTP_GET, sendDeviceHostname);
    radioWebServer.on("/api/hostname", HTTP_POST, handleSaveDeviceHostname);
    radioWebServer.on("/api/diagnostics", HTTP_GET, sendDiagnosticsSettings);
    radioWebServer.on("/api/diagnostics", HTTP_POST, handleSaveDiagnosticsSettings);
    radioWebServer.on("/api/diagnostics/live", HTTP_GET, sendDashboardMetrics);
    radioWebServer.on("/api/diagnostics/history", HTTP_GET, sendDashboardHistory);
    radioWebServer.on("/api/diagnostics/tasks", HTTP_POST, sampleIdleTasks);
    radioWebServer.on("/api/diagnostics/metrics", HTTP_GET, sendDiagnosticsMetrics);
    radioWebServer.on("/api/diagnostics/maintenance", HTTP_POST, handleRadioMaintenance);
    radioWebServer.on("/api/time/test", HTTP_POST, startTimeTest);
    radioWebServer.on("/api/time/test", HTTP_GET, sendTimeTest);
    radioWebServer.on("/api/clock", HTTP_GET, sendRadioClock);
    radioWebServer.on("/api/time", HTTP_GET, sendTimeSettings);
    radioWebServer.on("/api/time", HTTP_POST, handleSaveTimeSettings);
    radioWebServer.on("/api/stations/import", HTTP_GET, sendStationImportStatus);
    radioWebServer.on("/api/stations/import", HTTP_POST, finishReceivingStationImport, receiveStationImport);
    radioWebServer.on("/api/stations", HTTP_GET, sendRadioStationList);
    radioWebServer.on("/api/stations", HTTP_POST, handleSaveRadioStations);
    radioWebServer.on("/api/player", HTTP_GET, sendPlayerState);
    radioWebServer.on("/api/player", HTTP_POST, handlePlayerControl);
    radioWebServer.on("/api/sd/list", HTTP_GET, handleGetSdListing);
    radioWebServer.on("/api/sd/play", HTTP_POST, handlePlaySdFile);
    radioWebServer.on("/api/sd/eject", HTTP_POST, handleSdEject);
    radioWebServer.on("/api/sd/upload/start", HTTP_POST, handleStartSdUpload);
    radioWebServer.on("/api/sd/upload/chunk", HTTP_POST, handleSdUploadChunk, receiveSdUploadChunk);
    radioWebServer.on("/api/sd/upload", HTTP_DELETE, handleCancelSdUpload);
    radioWebServer.on("/api/sd/file", HTTP_DELETE, handleDeleteSdFile);
    radioWebServer.on("/api/sd/artwork", HTTP_GET, handleGetSdArtwork);
    radioWebServer.on("/api/audio-badge", HTTP_GET, handleGetAudioBadge);
    radioWebServer.on("/api/codec-icon", HTTP_GET, handleGetAudioBadge);
    radioWebServer.on("/api/icon", HTTP_GET, handleGetStationIcon);
    radioWebServer.on("/api/icon", HTTP_DELETE, handleDeleteStationIcon);
    radioWebServer.on("/api/icon", HTTP_POST,
                      handleRadioIconUploadComplete, handleRadioIconUpload);
    radioWebServer.onNotFound([]() {
        if (wifiAPActive) {
            const String setupUrl =
                "http://" + WiFi.softAPIP().toString() + "/";
            radioWebServer.sendHeader("Cache-Control", "no-store");
            radioWebServer.sendHeader("Location", setupUrl, true);
            radioWebServer.send(302, "text/plain", "");
            return;
        }
        sendJsonError(404, "Not found");
    });
    radioWebServer.enableDelay(false); // loop() already yields after servicing audio and HTTP.
    radioWebServer.begin();
    recordSerialDiagnostic("[Web] Radio settings server listening on port 80");
}

bool drawStationArtwork(LovyanGFX& target, uint32_t stationId,
                        int x, int y, int size, bool removeInvalid) {
    if (!radioIconCacheReady) return false;

    char path[32];
    if (!findStationIconPath(stationId, path, sizeof(path))) return false;

    const bool drawn = strstr(path, ".jpg")
        ? target.drawJpgFile(
              LittleFS, path, x, y, size, size, 0, 0,
              0.0f, 0.0f, datum_t::middle_center)
        : target.drawPngFile(
              LittleFS, path, x, y, size, size, 0, 0,
              0.0f, 0.0f, datum_t::middle_center);
    if (!drawn) {
        if (removeInvalid) deleteStationIcon(stationId);
        recordSerialDiagnostic("[Icons] Could not decode artwork for station ID %lu",
                               static_cast<unsigned long>(stationId));
    }
    return drawn;
}

void drawPlaybackArtwork(const RadioStation* station, const char* initials) {
    constexpr int inset = 5;
    constexpr int size = MAIN_ICON_SIZE - 2 * inset;
    constexpr int x = MAIN_ICON_X + inset;
    constexpr int y = MAIN_ICON_Y + inset;
    constexpr int initialOffset = (size - 16) / 2;

    // Supply explicitly allocated pixels so LovyanGFX cannot fall back to
    // internal DMA-capable RAM if PSRAM is tight.
    static std::unique_ptr<uint16_t, decltype(&free)> pixels(nullptr, &free);
    static LGFX_Sprite image;
    static uint32_t cachedStationId = 0;
    static uint32_t cachedVersion = 0;
    static char cachedInitials[3] = "";
    static bool decoded = false;

    const uint32_t stationId = station ? station->id : 0;
    const uint32_t version = station ? station->iconVersion : sdArtworkVersion;
    const bool hasArtwork = station ? station->iconExtension != 0 : bool(sdArtwork);
    if (hasArtwork && !pixels) {
        // Match LovyanGFX's extra pixel of padding for a 16-bit sprite.
        pixels.reset(static_cast<uint16_t*>(ps_malloc((size * size + 1) * sizeof(uint16_t))));
        if (pixels) {
            image.setColorDepth(16);
            image.setBuffer(pixels.get(), size, size);
        }
    }
    if (hasArtwork && pixels) {
        if (cachedStationId != stationId || cachedVersion != version ||
            strcmp(cachedInitials, initials) != 0) {
            cachedStationId = stationId;
            cachedVersion = version;
            strlcpy(cachedInitials, initials, sizeof(cachedInitials));
            display.waitDMA();
            image.fillSprite(BROWSER_PANEL);
            image.setFont(&lgfx::fonts::Font2);
            image.setTextColor(BROWSER_CORAL, BROWSER_PANEL);
            image.drawString(initials, initialOffset, initialOffset);
            if (station) {
                // A failed playback-screen decode must not write flash.
                decoded = drawStationArtwork(image, stationId, 0, 0, size, false);
            } else {
                decoded = sdArtworkIsJpeg
                    ? image.drawJpg(sdArtwork.get(), sdArtworkSize, 0, 0, size, size,
                                    0, 0, 0.0f, 0.0f, datum_t::middle_center)
                    : image.drawPng(sdArtwork.get(), sdArtworkSize, 0, 0, size, size,
                                    0, 0, 0.0f, 0.0f, datum_t::middle_center);
                if (!decoded) {
                    recordSerialDiagnostic("[SD] Embedded artwork could not be decoded");
                    sdArtwork.reset();
                }
            }
        }
        if (decoded) {
            image.pushSprite(&display, x, y);
            return;
        }
    }

    display.setTextColor(BROWSER_CORAL, BROWSER_PANEL);
    display.drawString(initials, x + initialOffset, y + initialOffset);
}

void invalidateMenuTileCache() {
    for (size_t slot = 0; slot < MENU_TILE_CACHE_SIZE; ++slot) {
        menuTileStationIndices[slot] = -1;
    }
}

float maxCarouselScroll(size_t entries) {
    return entries > MENU_VISIBLE_STATIONS
        ? static_cast<float>((entries - MENU_VISIBLE_STATIONS) * MENU_CARD_STRIDE)
        : 0.0f;
}

void clampMenuScrollPosition() {
    const float maxScroll = maxCarouselScroll(radioStationCount);
    if (menuScrollPositionPx < 0.0f) menuScrollPositionPx = 0.0f;
    if (menuScrollPositionPx > maxScroll) menuScrollPositionPx = maxScroll;
    menuFirstStation =
        static_cast<size_t>(menuScrollPositionPx / MENU_CARD_STRIDE);

}

size_t drawCarouselLabel(LovyanGFX& target, const char* text, int x, int y,
                         int width, bool ellipsis = true) {
    if (target.textWidth(text) <= width) {
        target.drawString(text, x, y);
        return strlen(text);
    }
    const char* suffix = ellipsis ? "..." : "";
    char label[SD_PATH_MAX + 3];
    strcpy(label, suffix);
    size_t length = 0;
    while (text[length]) {
        size_t next = length + 1;
        while ((text[next] & 0xc0) == 0x80) ++next;
        if (next + 4 > sizeof(label)) break;
        memcpy(label + length, text + length, next - length);
        strcpy(label + next, suffix);
        if (target.textWidth(label) > width) {
            strcpy(label + length, suffix);
            break;
        }
        length = next;
    }
    target.drawString(label, x, y);
    return length;
}

#ifdef H705_USB
void drawStationLabel(LovyanGFX& target, const char* name, int x, int y) {
    const int center = x + RADIO_CARD_SIZE / 2;
    target.setFont(&lgfx::fonts::Font4);
    target.setTextDatum(top_center);
    target.setTextSize(1);
    char line[sizeof(RadioStation::name)] = {};
    strlcpy(line, name, sizeof(line));
    int widest = target.textWidth(line);
    char* split = nullptr;
    // Balance both lines at word boundaries before narrowing the glyphs.
    if (widest > RADIO_CARD_SIZE) {
        for (char* p = line + 1; *p; ++p) {
            if (*p != ' ' || !p[1]) continue;
            *p = 0;
            const int left = target.textWidth(line);
            const int right = target.textWidth(p + 1);
            *p = ' ';
            if (max(left, right) < widest) {
                widest = max(left, right);
                split = p;
            }
        }
    }
    if (widest > RADIO_CARD_SIZE)
        target.setTextSize(max(0.75f, float(RADIO_CARD_SIZE - 2) / widest), 1.0f);
    if (split) {
        *split = 0;
        if (target.textWidth(line) > RADIO_CARD_SIZE) {
            *split = ' ';
            split = nullptr;
        }
    }
    const size_t used = drawCarouselLabel(target, line, center, y + 6, RADIO_CARD_SIZE, false);
    const char* rest = split ? split + 1 : line + used;
    while (*rest == ' ') ++rest;
    if (*rest) drawCarouselLabel(target, rest, center, y + 35, RADIO_CARD_SIZE);
    target.setTextDatum(top_left);
    target.setTextSize(1);
    target.setFont(&lgfx::fonts::Font2);
}
#endif

void drawMenuTileContents(LovyanGFX& target, size_t stationIndex,
                          int x, int y) {
    const bool selected = stationIndex == visibleStationIndex();
    const uint16_t background = BROWSER_PANEL;

    target.setFont(&lgfx::fonts::Font2);
    target.setTextSize(1);
    target.fillRoundRect(
        x, y, RADIO_CARD_SIZE, RADIO_CARD_SIZE, 8, background);
    target.drawRoundRect(
        x, y, RADIO_CARD_SIZE, RADIO_CARD_SIZE, 8,
        selected ? BROWSER_CORAL : BROWSER_BORDER);

    char initials[3];
    getStationInitials(radioStations[stationIndex].name, initials);
    target.setTextColor(BROWSER_CORAL, background);
    target.setTextDatum(middle_center);
    if (board::amoled) target.setFont(&lgfx::fonts::Font4);
    target.drawString(initials, x + RADIO_CARD_SIZE / 2, y + RADIO_CARD_SIZE / 2);
    target.setTextDatum(top_left);

    target.setFont(&lgfx::fonts::Font2);
    const int iconOffset = (RADIO_CARD_SIZE - RADIO_ICON_SIZE) / 2;
    drawStationArtwork(
        target, radioStations[stationIndex].id,
        x + iconOffset, y + iconOffset, RADIO_ICON_SIZE);

    const char* name = radioStations[stationIndex].name;
    target.setTextColor(TFT_WHITE, BROWSER_BACKGROUND);
#ifdef H705_USB
    drawStationLabel(target, name, x, y + RADIO_CARD_SIZE);
#else
    const size_t firstLine = drawCarouselLabel(target, name, x, y + RADIO_CARD_SIZE + 3,
                                               RADIO_CARD_SIZE, false);
    const char* continuation = name + firstLine;
    while (*continuation == ' ') ++continuation;
    if (*continuation) {
        drawCarouselLabel(target, continuation, x, y + RADIO_CARD_SIZE + 19, RADIO_CARD_SIZE);
    }
    target.setTextSize(1);
#endif
}

void renderMenuTile(size_t stationIndex, size_t slot) {
    LGFX_Sprite& tile = menuTileSprites[slot];
    const bool selected = stationIndex == visibleStationIndex();
    tile.fillSprite(BROWSER_BACKGROUND);
    drawMenuTileContents(tile, stationIndex, 0, 0);

    menuTileStationIndices[slot] = static_cast<int>(stationIndex);
    menuTileStationIds[slot] = radioStations[stationIndex].id;
    menuTileSelected[slot] = selected;
}

void drawMenuCarousel() {
    markDisplayDirty();
    clampMenuScrollPosition();
    if (!radioStationCount) {
        display.fillRect(0, MENU_CARD_Y, board::UI_WIDTH, MENU_TILE_HEIGHT, BROWSER_BACKGROUND);
        display.setFont(&lgfx::fonts::Font2);
        display.setTextSize(1);
        display.setTextDatum(top_left);
        display.setTextColor(TFT_WHITE, BROWSER_BACKGROUND);
        display.drawString("No stations", MENU_CARD_X, MENU_CARD_Y + 4);
        return;
    }
    const int scrollPx = static_cast<int>(menuScrollPositionPx);
    if (!menuCarouselFrameReady) {
        display.fillRect(0, MENU_CARD_Y, board::UI_WIDTH, MENU_TILE_HEIGHT, BROWSER_BACKGROUND);
        display.setClipRect(0, MENU_CARD_Y, board::UI_WIDTH, MENU_TILE_HEIGHT);
        const size_t firstTile =
            menuFirstStation > 0 ? menuFirstStation - 1 : 0;
        const size_t lastTile = min(
            radioStationCount,
            menuFirstStation + MENU_VISIBLE_STATIONS + 2);
        for (size_t stationIndex = firstTile;
             stationIndex < lastTile;
             ++stationIndex) {
            const int x = MENU_CARD_X + static_cast<int>(stationIndex) * MENU_CARD_STRIDE - scrollPx;
            drawMenuTileContents(
                display, stationIndex, x, MENU_CARD_Y);
        }
        display.clearClipRect();
        return;
    }

    menuCarouselFrame.fillSprite(BROWSER_BACKGROUND);
    const size_t firstTile =
        menuFirstStation > 0 ? menuFirstStation - 1 : 0;
    const size_t lastTile = min(
        radioStationCount,
        menuFirstStation + MENU_VISIBLE_STATIONS + 2);

    for (size_t stationIndex = firstTile;
         stationIndex < lastTile;
         ++stationIndex) {
        const size_t slot = stationIndex % MENU_TILE_CACHE_SIZE;
        if (menuTileCacheReady &&
            (menuTileStationIndices[slot] !=
                 static_cast<int>(stationIndex) ||
             menuTileStationIds[slot] != radioStations[stationIndex].id ||
             menuTileSelected[slot] !=
                 (stationIndex == visibleStationIndex()))) {
            renderMenuTile(stationIndex, slot);
        }

        const int x = MENU_CARD_X + static_cast<int>(stationIndex) * MENU_CARD_STRIDE - scrollPx;
        if (menuTileCacheReady) {
            menuTileSprites[slot].pushSprite(&menuCarouselFrame, x, 0);
        } else {
            drawMenuTileContents(menuCarouselFrame, stationIndex, x, 0);
        }
    }

    menuCarouselFrame.pushSprite(&display, 0, MENU_CARD_Y);
}

void initMenuCarousel() {
    menuCarouselFrame.setPsram(true);
    menuCarouselFrame.setColorDepth(16);
    menuCarouselFrameReady =
        menuCarouselFrame.createSprite(board::UI_WIDTH, MENU_TILE_HEIGHT) != nullptr;
    if (!menuCarouselFrameReady) {
        recordSerialDiagnostic("[Menu] Could not allocate carousel frame");
        return;
    }

    menuTileCacheReady = menuCarouselFrameReady;
    for (size_t slot = 0; slot < MENU_TILE_CACHE_SIZE; ++slot) {
        menuTileSprites[slot].setPsram(true);
        menuTileSprites[slot].setColorDepth(16);
        if (!menuTileSprites[slot].createSprite(
                MENU_CARD_STRIDE, MENU_TILE_HEIGHT)) {
            menuTileCacheReady = false;
            recordSerialDiagnostic("[Menu] Could not allocate tile cache %u\n",
                          static_cast<unsigned>(slot));
            for (size_t i = 0; i < slot; ++i) menuTileSprites[i].deleteSprite();
            break;
        }
    }
}

namespace {
struct SdBrowserEntry {
    char path[SD_PATH_MAX];
    char artist[64];
    char title[96];
    bool directory;
    bool tagsRead;
};

void readId3BrowserText(File& file, uint32_t offset, uint32_t size, char* text, size_t capacity) {
    uint8_t bytes[192];
    const size_t length = min(size_t(size), sizeof(bytes));
    if (length < 2 || !readSdBytes(file, offset, bytes, length)) return;
    const uint8_t encoding = bytes[0];
    if (encoding == 3) {
        const size_t count = min(length - 1, capacity - 1);
        memcpy(text, bytes + 1, count);
        text[count] = '\0';
        return;
    }
    if (encoding > 2) return;
    size_t in = 1;
    size_t out = 0;
    const bool littleEndian = encoding == 1 && length >= 3 && bytes[1] == 0xff && bytes[2] == 0xfe;
    if (encoding == 1 && length >= 3 &&
        (littleEndian || (bytes[1] == 0xfe && bytes[2] == 0xff))) in += 2;
    while (in < length) {
        uint16_t code = bytes[in++];
        if (encoding != 0) {
            if (in >= length) break;
            const uint8_t next = bytes[in++];
            code = littleEndian ? code | (next << 8) : (code << 8) | next;
        }
        if (!code) break;
        if (code >= 0xd800 && code <= 0xdfff) code = '?';
        const size_t width = code < 0x80 ? 1 : code < 0x800 ? 2 : 3;
        if (out + width >= capacity) break;
        if (width == 3) text[out++] = static_cast<char>(0xe0 | (code >> 12));
        if (width >= 2) {
            text[out++] = static_cast<char>((width == 2 ? 0xc0 : 0x80) |
                                           ((code >> 6) & (width == 2 ? 0x1f : 0x3f)));
        }
        text[out++] = static_cast<char>(width == 1 ? code : 0x80 | (code & 0x3f));
    }
    text[out] = '\0';
}

template <typename Read>
void readBrowserComments(Read read, uint32_t pos, uint32_t end, SdBrowserEntry& entry) {
    uint8_t field[4];
    if (end - pos < 4 || !read(pos, field, 4)) return;
    pos += 4;
    const uint32_t vendor = readLittleEndian32(field);
    if (vendor > end - pos || end - pos - vendor < 4) return;
    pos += vendor;
    if (!read(pos, field, 4)) return;
    pos += 4;
    const uint32_t comments = min<uint32_t>(readLittleEndian32(field), 128);
    for (uint32_t i = 0; i < comments && end - pos >= 4; ++i) {
        if (!read(pos, field, 4)) return;
        pos += 4;
        const uint32_t size = readLittleEndian32(field);
        if (size > end - pos) return;
        char text[104] = {};
        const size_t length = min(size_t(size), sizeof(text) - 1);
        if (length && !read(pos, reinterpret_cast<uint8_t*>(text), length)) return;
        if (strncasecmp(text, "ARTIST=", 7) == 0) strlcpy(entry.artist, text + 7, sizeof(entry.artist));
        if (strncasecmp(text, "TITLE=", 6) == 0) strlcpy(entry.title, text + 6, sizeof(entry.title));
        if (entry.artist[0] && entry.title[0]) return;
        pos += size;
    }
}

void readBrowserId3(File& file, uint32_t pos, uint32_t end, SdBrowserEntry& entry) {
    unsigned frames = 0;
    visitId3Frames(file, pos, end, [&](const uint8_t* frame, bool v22, uint32_t offset, uint32_t size) {
        if (++frames > 64) return true;
        if (frame[9] != 0) return false;
        if (memcmp(frame, v22 ? "TT2" : "TIT2", v22 ? 3 : 4) == 0) {
            readId3BrowserText(file, offset, size, entry.title, sizeof(entry.title));
        } else if (memcmp(frame, v22 ? "TP1" : "TPE1", v22 ? 3 : 4) == 0) {
            readId3BrowserText(file, offset, size, entry.artist, sizeof(entry.artist));
        }
        return entry.artist[0] && entry.title[0];
    });
}

void readSdBrowserTags(SdBrowserEntry& entry) {
    entry.tagsRead = true;
    File file = SD.open(entry.path, FILE_READ);
    uint8_t header[12];
    if (!file || file.size() > UINT32_MAX || !readSdBytes(file, 0, header, sizeof(header))) return;
    const uint32_t end = file.size();
    if (memcmp(header, "fLaC", 4) == 0) {
        for (uint32_t pos = 4, blocks = 0; end - pos >= 4 && blocks < 32; ++blocks) {
            if (!readSdBytes(file, pos, header, 4)) break;
            pos += 4;
            const uint32_t length = readBigEndian32(header) & 0xffffff;
            if (length > end - pos) break;
            if ((header[0] & 0x7f) == 4) {
                readBrowserComments([&](uint32_t offset, uint8_t* data, size_t size) {
                    return readSdBytes(file, offset, data, size);
                }, pos, pos + length, entry);
                break;
            }
            if (header[0] & 0x80) break;
            pos += length;
        }
    } else if (memcmp(header, "OggS", 4) == 0) {
        visitOggComments(file, end, 16 * 1024, [&](const uint8_t* packet, uint32_t size) {
            uint32_t offset = 0;
            if (size >= 7 && memcmp(packet, "\x03vorbis", 7) == 0) offset = 7;
            else if (size >= 8 && memcmp(packet, "OpusTags", 8) == 0) offset = 8;
            if (!offset) return false;
            readBrowserComments([&](uint32_t position, uint8_t* data, size_t length) {
                if (position > size || length > size - position) return false;
                memcpy(data, packet + position, length);
                return true;
            }, offset, size, entry);
            return true;
        });
    } else if (memcmp(header + 4, "ftyp", 4) == 0) {
        readMp4TrackText(file, end, "\xA9nam", entry.title, sizeof(entry.title));
        readMp4TrackText(file, end, "\xA9" "ART", entry.artist, sizeof(entry.artist));
        if (!entry.artist[0]) readMp4TrackText(file, end, "\xA9" "art", entry.artist, sizeof(entry.artist));
    } else if (memcmp(header, "caff", 4) == 0) {
        readCafTrackTags(file, end, entry.title, sizeof(entry.title),
                         entry.artist, sizeof(entry.artist), nullptr, 0);
    } else if (memcmp(header, "ID3", 3) == 0) {
        readBrowserId3(file, 0, end, entry);
    } else if (memcmp(header, "RIFF", 4) == 0 && memcmp(header + 8, "WAVE", 4) == 0) {
        for (uint32_t pos = 12, chunks = 0; end - pos >= 8 && chunks < 32; ++chunks) {
            if (!readSdBytes(file, pos, header, 8)) break;
            pos += 8;
            const uint32_t length = readLittleEndian32(header + 4);
            if (length > end - pos) break;
            if (strncasecmp(reinterpret_cast<const char*>(header), "ID3 ", 4) == 0) {
                readBrowserId3(file, pos, pos + length, entry);
                break;
            }
            pos += length;
            if ((length & 1) && pos < end) ++pos;
        }
    }
}

std::vector<File> sdMusicSearch;
uint32_t sdBrowserOffset = 0;
char sdBrowserPath[SD_PATH_MAX] = "/";
std::unique_ptr<SdBrowserEntry, decltype(&free)> sdBrowserEntries(nullptr, &free);
size_t sdBrowserCount = 0;
size_t sdBrowserCapacity = 0;
float sdBrowserScrollPx = 0.0f;
bool sdBrowserLoading = false;
const char* sdBrowserError = nullptr;

bool appendSdBrowserEntry(const char* path, bool directory) {
    if (sdBrowserCount == sdBrowserCapacity) {
        // Keep browsing allocations in PSRAM and leave room for playback buffers.
        constexpr size_t maxEntries = SD_PAGE_SIZE;
        const size_t capacity = min(maxEntries, sdBrowserCapacity ? sdBrowserCapacity * 2 : 16);
        if (capacity == sdBrowserCapacity) return false;
        auto* entries = static_cast<SdBrowserEntry*>(ps_malloc(capacity * sizeof(SdBrowserEntry)));
        if (!entries) return false;
        if (sdBrowserCount) {
            memcpy(entries, sdBrowserEntries.get(), sdBrowserCount * sizeof(SdBrowserEntry));
        }
        sdBrowserEntries.reset(entries);
        sdBrowserCapacity = capacity;
    }
    SdBrowserEntry& entry = sdBrowserEntries.get()[sdBrowserCount++];
    entry = {};
    strlcpy(entry.path, path, sizeof(entry.path));
    entry.directory = directory;
    return true;
}

const char* sdEntryName(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

bool isVisibleSdEntry(const String& path, bool directory) {
    if (path.length() >= SD_PATH_MAX) return false;
    const char* name = sdEntryName(path.c_str());
    if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    return directory ? strcasecmp(name, "System Volume Information") != 0
                     : isSupportedSdAudioFile(path);
}

void drawBrowserHeading(const char* title) {
    display.fillRect(0, CONTENT_Y, board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y, BROWSER_BACKGROUND);
    display.setTextDatum(top_left);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.fillCircle(17, 42, 5, BROWSER_CORAL);
    display.setTextColor(TFT_WHITE, BROWSER_BACKGROUND);
    display.drawString(title, 29, 34);
}

int sdBrowserCardY() {
    return sdBrowserOffset || touchPage.more() || strcmp(sdBrowserPath, "/")
        ? SD_FOLDER_CARD_Y : MENU_CARD_Y;
}

void publishTouchPage() {
    if (!touchPage.ready && !touchPage.error) return;
    sdBrowserError = touchPage.error;
    for (size_t i = 0; i < min(touchPage.count, SD_PAGE_SIZE); ++i) {
        const auto& entry = touchPage.entries.get()[i];
        if (!appendSdBrowserEntry(entry.path, entry.directory)) {
            sdBrowserError = "Folder listing reached memory limit";
            break;
        }
    }
    sdBrowserLoading = false;
}

void resetSdBrowserFolder(uint32_t offset = 0) {
    sdBrowserOffset = offset;
    sdBrowserScrollPx = 0;
    sdBrowserCount = 0;
    sdBrowserLoading = true;
    sdBrowserError = nullptr;
    touchPage.request(sdBrowserPath, offset);
    publishTouchPage();
}

void updateSdBrowser(uint32_t now) {
    if (!sdCardReady || sdSuspect || !wifiCredentialsConfigured) return;
    if (sdRootPending && !sdUpload.id && takeSdReadSlot(now)) {
        sdRootPending = false;
        File root = SD.open("/", FILE_READ);
        if (root && root.isDirectory()) sdMusicSearch.push_back(std::move(root));
        else checkSdIdentity();
        return;
    }
    if (!playbackState.running && !sdPlaybackActive && !sdUpload.id && !radioStartup.request) {
        sdIndexing = stepSdIndex();
        if (sdMusicAvailable) sdMusicSearch.clear();
    }
    if (currentScreen == SCREEN_SD_BROWSER && sdBrowserLoading) {
        touchPage.step(now);
        publishTouchPage();
        if (!sdBrowserLoading) drawSdBrowserScreen();
        return;
    }
    if (sdMusicSearch.empty() && currentScreen != SCREEN_SD_BROWSER) return;

    // Reading tags can involve multiple seeks. Read visible tags between SD
    // tracks and use the player's own metadata for the active track.
    if (currentScreen == SCREEN_SD_BROWSER && !sdPlaybackActive &&
        !menuTouchActive && !menuMotionActive) {
        const size_t first = static_cast<size_t>(sdBrowserScrollPx / MENU_CARD_STRIDE);
        for (size_t i = first; i < min(sdBrowserCount, first + MENU_VISIBLE_STATIONS); ++i) {
            SdBrowserEntry& entry = sdBrowserEntries.get()[i];
            if (entry.directory || entry.tagsRead) continue;
            if (!takeSdReadSlot(now)) return;
            readSdBrowserTags(entry);
            drawSdBrowserScreen();
            return;
        }
    }
    if (!sdMusicSearch.empty() && takeSdReadSlot(now)) {
        bool directory = false;
        const String path = sdMusicSearch.back().getNextFileName(&directory);
        if (path.isEmpty()) {
            sdMusicSearch.pop_back();
        } else if (isVisibleSdEntry(path, directory)) {
            File entry = SD.open(path.c_str(), FILE_READ);
            if (entry && directory && entry.isDirectory()) {
                sdMusicSearch.push_back(std::move(entry));
            } else if (entry && !directory && entry.size() > 0) {
                sdMusicAvailable = true;
                sdMusicSearch.clear();
            }
        }
    }
}
}

void onSdContentsChanged(const char* path, bool uploaded) {
    ++sdContentsVersion;
    for (auto& page : webPages) page.clear();
    touchPage.clear();
    invalidateSdIndexFolder(path);
    sdIndexing = true;
    sdMusicSearch.clear();
    sdRootPending = false;
    sdMusicAvailable = uploaded;
    if (!uploaded) {
        File root = SD.open("/", FILE_READ);
        if (root && root.isDirectory()) sdMusicSearch.push_back(std::move(root));
    }
    resetSdBrowserFolder();
    if (currentScreen == SCREEN_SD_BROWSER) drawSdBrowserScreen();
}

void setScreenMode(ScreenMode mode) {
    if (mode == currentScreen) return;
#ifdef H705_USB
    display.invalidatePage();
    settingsTap = {};
#endif
    volumePanelOpen = false;
    volumeDragging = false;
    if (currentScreen == SCREEN_MENU || currentScreen == SCREEN_SD_BROWSER) {
        display.waitDMA();
        if (currentScreen == SCREEN_MENU) {
            for (auto& tile : menuTileSprites) tile.deleteSprite();
        }
        menuCarouselFrame.deleteSprite();
        menuTileCacheReady = false;
        menuCarouselFrameReady = false;
    }
    currentScreen = mode;
    if (mode == SCREEN_MENU) initMenuCarousel();
    else if (mode == SCREEN_SD_BROWSER) {
        menuCarouselFrame.setPsram(true);
        menuCarouselFrame.setColorDepth(16);
        menuCarouselFrameReady = menuCarouselFrame.createSprite(board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y) != nullptr;
    }
}

void drawMenuScreen(bool reusePreparedTiles) {
    setScreenMode(SCREEN_MENU);
    clampMenuScrollPosition();

    display.fillRect(0, CONTENT_Y, board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y, BROWSER_BACKGROUND);
    if (!reusePreparedTiles) invalidateMenuTileCache();
    drawMenuCarousel();
}

void drawSdBrowserScreen() {
    markDisplayDirty();
    if (currentScreen != SCREEN_SD_BROWSER) {
        setScreenMode(SCREEN_SD_BROWSER);
        if (!sdBrowserCount && !sdBrowserLoading && !sdBrowserError) resetSdBrowserFolder();
    }
    const int displayCardY = sdBrowserCardY();
    const int origin = menuCarouselFrameReady ? CONTENT_Y : 0;
    const int cardY = displayCardY - origin;
    LovyanGFX& target = menuCarouselFrameReady
        ? static_cast<LovyanGFX&>(menuCarouselFrame) : display;
    target.startWrite();
    target.fillRect(0, CONTENT_Y - origin, board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y, BROWSER_BACKGROUND);
    target.setTextDatum(top_left);
    target.setFont(&lgfx::fonts::Font2);
    target.setTextSize(1);
    target.setTextColor(TFT_WHITE, BROWSER_BACKGROUND);
    if (displayCardY == SD_FOLDER_CARD_Y) {
        const bool paged = sdBrowserOffset || touchPage.more();
        target.setClipRect(12, CONTENT_Y - origin, paged ? 114 : 226, 22);
        const char* folderLabel = sdBrowserCount && sdBrowserError
            ? sdBrowserError : sdEntryName(sdBrowserPath);
        target.drawString(folderLabel, 12, CONTENT_Y + 3 - origin);
        target.clearClipRect();
        if (paged) {
            if (sdBrowserOffset) target.drawString("<", 140, CONTENT_Y + 4 - origin);
            target.drawString(String(1 + sdBrowserOffset / SD_PAGE_SIZE), 173, CONTENT_Y + 4 - origin);
            if (touchPage.more()) target.drawString(">", 222, CONTENT_Y + 4 - origin);
        }
        if (strcmp(sdBrowserPath, "/")) {
            target.fillRoundRect(250, CONTENT_Y + 1 - origin, 57, 22, 9, BROWSER_PANEL);
            target.drawString("Up", 271, CONTENT_Y + 4 - origin);
        }
    }
    if (!sdBrowserCount || (sdBrowserError && displayCardY != SD_FOLDER_CARD_Y)) {
        const char* message = sdBrowserError ? sdBrowserError :
            sdBrowserLoading ? "Loading folder..." : "This folder is empty";
        target.drawString(message, 16, sdBrowserCount ? 153 - origin : cardY + 8);
    }

    const int scroll = static_cast<int>(sdBrowserScrollPx);
    const size_t start = static_cast<size_t>(scroll / MENU_CARD_STRIDE);
    target.setClipRect(0, cardY, board::UI_WIDTH, board::UI_HEIGHT - displayCardY);
    for (size_t i = start; i < min(sdBrowserCount, start + MENU_VISIBLE_STATIONS + 1); ++i) {
        const SdBrowserEntry& entry = sdBrowserEntries.get()[i];
        const int x = MENU_CARD_X + static_cast<int>(i * MENU_CARD_STRIDE) - scroll;
        const bool playing = sdPlaybackActive && strcmp(entry.path, sdPlaybackPath) == 0;
        target.fillRoundRect(x, cardY, MENU_CARD_SIZE, MENU_CARD_SIZE, 10, BROWSER_PANEL);
        target.drawRoundRect(x, cardY, MENU_CARD_SIZE, MENU_CARD_SIZE, 10,
                              playing ? BROWSER_CORAL : BROWSER_BORDER);
        const int cx = x + MENU_CARD_SIZE / 2, cy = cardY + MENU_CARD_SIZE / 2;
        if (entry.directory) {
            constexpr int half = board::amoled ? 35 : 21;
            target.fillRoundRect(cx - half, cy - (board::amoled ? 24 : 12),
                                 board::amoled ? 37 : 26, board::amoled ? 20 : 12,
                                 board::amoled ? 4 : 3, BROWSER_CORAL);
            target.fillRoundRect(cx - half, cy - (board::amoled ? 13 : 6),
                                 2 * half, board::amoled ? 40 : 24, board::amoled ? 7 : 4, BROWSER_CORAL);
        } else {
            constexpr int r = board::amoled ? 34 : 22;
            constexpr int d = board::amoled ? 16 : 10;
            target.fillCircle(cx, cy, r, BROWSER_CORAL);
            target.fillTriangle(cx - d / 2, cy - d, cx - d / 2, cy + d, cx + d, cy, BROWSER_PANEL);
        }
        const char* name = sdEntryName(entry.path);
#ifdef H705_USB
        target.setFont(&lgfx::fonts::Font4);
        target.setTextDatum(top_center);
        target.setTextSize(0.80f);
        const int labelY = cardY + MENU_CARD_SIZE + 4;
        if (entry.directory) {
            const size_t used = drawCarouselLabel(target, name, cx, labelY, MENU_CARD_SIZE, false);
            const char* rest = name + used;
            while (*rest == ' ') ++rest;
            if (*rest) drawCarouselLabel(target, rest, cx, labelY + 23, MENU_CARD_SIZE);
        } else {
            const char* artist = playing && trackArtist[0] ? trackArtist : entry.artist;
            if (playing && trackTitle[0]) name = trackTitle;
            else if (entry.title[0]) name = entry.title;
            drawCarouselLabel(target, artist[0] ? artist : "Unknown artist", cx, labelY, MENU_CARD_SIZE);
            drawCarouselLabel(target, name, cx, labelY + 23, MENU_CARD_SIZE);
        }
        target.setTextDatum(top_left);
        target.setTextSize(1);
        target.setFont(&lgfx::fonts::Font2);
#else
        if (!entry.directory) {
            const char* artist = playing && trackArtist[0] ? trackArtist : entry.artist;
            drawCarouselLabel(target, artist[0] ? artist : "Unknown artist",
                              x, cardY + MENU_CARD_SIZE + 2, MENU_CARD_SIZE);
            if (playing && trackTitle[0]) name = trackTitle;
            else if (entry.title[0]) name = entry.title;
        }
        drawCarouselLabel(target, name, x,
                          cardY + MENU_CARD_SIZE + (entry.directory ? 2 : 16), MENU_CARD_SIZE);
#endif
    }
    target.clearClipRect();
    target.endWrite();
    if (menuCarouselFrameReady) menuCarouselFrame.pushSprite(&display, 0, CONTENT_Y);
}

void drawSettingsConfirmation(bool restart) {
    using namespace confirmation;
    const int center = panel.x + panel.w / 2;
    const auto box = [](Rect r, int radius, uint16_t fill, uint16_t edge) {
        display.fillRoundRect(r.x, r.y, r.w, r.h, radius, fill);
        display.drawRoundRect(r.x, r.y, r.w, r.h, radius, edge);
    };
    constexpr uint16_t panelFill = board::amoled ? BROWSER_PANEL : 0x2104;
    box(panel, board::amoled ? 16 : 8, panelFill, board::amoled ? BROWSER_CORAL : TFT_ORANGE);
    display.setFont(board::amoled ? &lgfx::fonts::Font4 : &lgfx::fonts::Font2);
    display.setTextSize(1);
    display.setTextDatum(middle_center);
    display.setTextColor(TFT_WHITE, panelFill);
    display.drawString(firmwareInstallConfirmationVisible ? "Install firmware update?" : restoreConfirmationVisible ? "Restore factory stations?" : sdEjectConfirm ? "Eject SD card?" : restart ? "Restart?" : "Reset Wi-Fi?",
                       center, board::amoled ? 85 : 61);
    display.drawString(firmwareInstallConfirmationVisible ? "The radio will restart after installation." : restoreConfirmationVisible ? "Replace stations and artwork?" : sdEjectConfirm ? "Stop the track and eject the card?" :
                       restart ? "Playback will stop during restart" : wifiResetFailed
                           ? "Could not erase credentials"
                           : "Erase saved network and password?",
                       center, board::amoled ? 130 : 84);
    const auto button = [&](Rect r, const char* label, uint16_t fill, uint16_t edge, uint16_t text) {
        box(r, board::amoled ? 12 : 5, fill, edge);
        display.setTextColor(text, fill);
        display.drawString(label, r.x + r.w / 2, r.y + r.h / 2);
    };
    const char* action = firmwareInstallConfirmationVisible ? "Install" :
        restoreConfirmationVisible ? "Restore" : sdEjectConfirm ? "Eject" : restart ? "Restart" : "Reset";
    if (board::amoled) {
        button(cancel, "Cancel", TFT_BLACK, BROWSER_CORAL, BROWSER_CORAL);
        button(confirm, action, BROWSER_CORAL, BROWSER_CORAL, TFT_BLACK);
    } else {
        button(cancel, "Cancel", 0x4208, TFT_LIGHTGREY, TFT_WHITE);
        button(confirm, action, 0xA000, TFT_RED, TFT_WHITE);
    }
    display.setTextDatum(top_left);
    display.setFont(&lgfx::fonts::Font2);
}

void drawFirmwareInstallConfirmation() {
    display.fillRoundRect(16, 49, 288, 108, 8, 0x2104);
    display.drawRoundRect(16, 49, 288, 108, 8, TFT_ORANGE);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.setTextDatum(middle_center);
    display.setTextColor(TFT_WHITE, 0x2104);
    display.drawString("Install firmware update?", 160, 68);
    display.drawString("Playback will stop and the radio", 160, 87);
    display.drawString("will restart after installation.", 160, 101);
    display.fillRoundRect(35, 119, 112, 31, 5, 0x4208);
    display.drawRoundRect(35, 119, 112, 31, 5, TFT_LIGHTGREY);
    display.fillRoundRect(173, 119, 112, 31, 5, 0x1830);
    display.drawRoundRect(173, 119, 112, 31, 5, TFT_GREEN);
    display.drawString("Cancel", 91, 135);
    display.drawString("Install", 229, 135);
    display.setTextDatum(top_left);
}

void drawFirmwareUpdateProgress(uint8_t progress, bool opening, uint8_t previousProgress) {
    markDisplayDirty();
#ifdef H705_USB
    if (opening) {
        display.fillRect(0, CONTENT_Y, board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y, TFT_BLACK);
        display.setFont(&lgfx::fonts::Font4);
        display.setTextSize(1);
        display.setTextColor(TFT_WHITE, TFT_BLACK);
        display.setTextDatum(middle_center);
        display.drawString("Installing firmware", 268, 78);
        display.drawString("Keep the radio powered on", 268, 198);
        display.drawRoundRect(58, 143, 420, 16, 5, BROWSER_CORAL);
    }
    display.setTextDatum(middle_center);
    display.setTextPadding(120);
    display.drawString(String(progress) + "%", 268, 116);
    display.setTextPadding(0);
    display.setTextDatum(top_left);
    display.fillRect(60, 145, 416 * progress / 100, 12, BROWSER_CORAL);
    return;
#endif
    if (opening) {
        display.fillRect(0, CONTENT_Y, board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y, BROWSER_BACKGROUND);
        display.fillRoundRect(16, 48, 288, 112, 8, BROWSER_PANEL);
        display.drawRoundRect(16, 48, 288, 112, 8, BROWSER_CORAL);
        display.drawRoundRect(34, 112, 252, 12, 4, BROWSER_BORDER);
    }
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.setTextDatum(middle_center);
    display.setTextColor(TFT_WHITE, BROWSER_PANEL);
    if (opening) {
        display.drawString("Installing firmware", 160, 70);
        display.drawString("Keep the radio powered on", 160, 143);
    }
    char label[24];
    snprintf(label, sizeof(label), "%u%% complete", static_cast<unsigned>(progress));
    display.setTextPadding(124);
    display.drawString(label, 160, 94);
    display.setTextPadding(0);
    display.setTextDatum(top_left);

    const int width = static_cast<int>(progress) * 248 / 100;
    const int previousWidth = opening ? 0 : static_cast<int>(previousProgress) * 248 / 100;
    if (width > previousWidth) {
        display.fillRect(36 + previousWidth, 114, width - previousWidth, 8, BROWSER_CORAL);
    } else if (width < previousWidth) {
        display.fillRect(36 + width, 114, previousWidth - width, 8, BROWSER_PANEL);
    }
}

void drawSettingsButton(int x, uint16_t fill, uint16_t text,
                        const char* firstLine, const char* secondLine) {
    display.fillRoundRect(x, WIFI_SETUP_BUTTON_Y, SETTINGS_BUTTON_WIDTH,
                          SETTINGS_BUTTON_HEIGHT, 14, fill);
    display.drawRoundRect(x, WIFI_SETUP_BUTTON_Y, SETTINGS_BUTTON_WIDTH,
                          SETTINGS_BUTTON_HEIGHT, 14, board::amoled ? BROWSER_CORAL : BROWSER_BORDER);
    display.setTextDatum(middle_center);
    display.setTextColor(text, fill);
    const int center = x + SETTINGS_BUTTON_WIDTH / 2;
    constexpr int mid = WIFI_SETUP_BUTTON_Y + SETTINGS_BUTTON_HEIGHT / 2;
    display.drawString(firstLine, center, secondLine ? (board::amoled ? mid - 15 : 82) : mid);
    if (secondLine) display.drawString(secondLine, center, board::amoled ? mid + 15 : 104);
    display.setTextDatum(top_left);
}

void drawWiFiSetupScreen() {
    markDisplayDirty();
    setScreenMode(SCREEN_WIFI_SETUP);
    display.fillRect(0, CONTENT_Y, board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y, TFT_BLACK);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.setTextColor(TFT_WHITE, TFT_BLACK);

#ifdef H705_USB
    display.setTextDatum(top_left);
    display.setFont(&lgfx::fonts::Font4);
    if (!wifiCredentialsConfigured) {
        display.drawString("Wi-Fi setup", 18, 44);
        display.setTextColor(BROWSER_CORAL, TFT_BLACK);
        display.drawString(wifiAPActive ? "1   Join ESP32-Radio-Setup" : "Setup hotspot unavailable", 18, 92);
        display.drawString(wifiAPActive ? "2   Open http://192.168.4.1" : "Check power and restart", 18, 136);
        display.setFont(&lgfx::fonts::Font2);
        display.drawString(String("Device   /   ") + deviceHostname, 18, 198);
        return;
    }
    drawnUpdateLabel = updateButtonLabel(getFirmwareUpdateSnapshot().state);
    display.setTextSize(0.84f);
    const char* first = "Check for";
    const char* second = "update";
    switch (drawnUpdateLabel) {
        case UpdateLabel::Checking: first = "Checking"; second = nullptr; break;
        case UpdateLabel::None: first = "No"; break;
        case UpdateLabel::Available: first = "Update"; second = "now"; break;
        case UpdateLabel::Error: first = "Try"; second = "again"; break;
        case UpdateLabel::Check: break;
    }
    const bool invert = drawnUpdateLabel == UpdateLabel::Available;
    drawSettingsButton(FIRMWARE_UPDATE_BUTTON_X, invert ? BROWSER_CORAL : TFT_BLACK,
                       invert ? TFT_BLACK : TFT_WHITE, first, second);
    drawSettingsButton(RESTART_BUTTON_X, TFT_BLACK, TFT_WHITE, "Restart", "radio");
    drawSettingsButton(WIFI_RESET_BUTTON_X, TFT_BLACK, TFT_WHITE, "Reset", "Wi-Fi");
    drawSettingsButton(RESTORE_BUTTON_X, TFT_BLACK, TFT_WHITE, "Restore", "stations");
    display.setTextSize(1);
    display.setFont(&lgfx::fonts::Font2);
#else
    if (!wifiCredentialsConfigured) {
        display.drawString("Initial Wi-Fi setup", 10, 39);
        if (wifiAPActive) {
            display.drawString("Join open Wi-Fi: ESP32-Radio-Setup", 10, 65);
            char hostnameLabel[48];
            snprintf(hostnameLabel, sizeof(hostnameLabel),
                     "Device: %s", deviceHostname);
            display.setClipRect(10, 89, 300, 18);
            display.drawString(hostnameLabel, 10, 89);
            display.clearClipRect();
            display.drawString("Open http://192.168.4.1", 10, 113);
            display.drawString("Configure Wi-Fi in your browser", 10, 143);
        } else {
            display.drawString("Setup hotspot failed to start", 10, 82);
            display.drawString("Check power and restart device", 10, 111);
        }
        return;
    }

    drawBrowserHeading("Settings");
    if (sdCardReady || cardState == CardState::Ejected) {
        display.fillRoundRect(197, 32, 112, 23, 9, BROWSER_PANEL);
        display.setTextColor(TFT_WHITE, BROWSER_PANEL);
        display.drawString(sdCardReady ? "Eject SD card" : "Mount SD", 207, 35);
    }
    drawSettingsButton(WIFI_RESET_BUTTON_X, BROWSER_PANEL, TFT_WHITE, "Wi-Fi", "reset");
    const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
    const bool checking = update.state == FirmwareUpdateState::Checking;
    const bool available = update.state == FirmwareUpdateState::Available;
    drawSettingsButton(FIRMWARE_UPDATE_BUTTON_X,
                       checking ? BROWSER_PANEL : BROWSER_CORAL,
                       checking ? TFT_LIGHTGREY : BROWSER_PANEL,
                       checking ? "Checking" : available ? "Install" : "Check",
                       available ? "update" : "updates");
    drawSettingsButton(RESTART_BUTTON_X, BROWSER_PANEL, TFT_WHITE, "Restart", nullptr);

    display.setTextColor(TFT_WHITE, BROWSER_BACKGROUND);
    display.setClipRect(12, 135, 296, 34);
    char updateMessage[64];
    if (firmwareUpdateTouchMessage[0]) {
        snprintf(updateMessage, sizeof(updateMessage), "%s",
                 firmwareUpdateTouchMessage);
    } else {
        switch (update.state) {
        case FirmwareUpdateState::Checking:
            snprintf(updateMessage, sizeof(updateMessage), "Checking for updates...");
            break;
        case FirmwareUpdateState::Available:
            snprintf(updateMessage, sizeof(updateMessage), "v%.24s available",
                     update.latestVersion);
            break;
        case FirmwareUpdateState::UpToDate:
            snprintf(updateMessage, sizeof(updateMessage),
                     "Firmware is up to date (v%s)", FIRMWARE_VERSION);
            break;
        case FirmwareUpdateState::Installing:
            snprintf(updateMessage, sizeof(updateMessage), "Installing update; restarting...");
            break;
        case FirmwareUpdateState::CheckUnavailable:
            snprintf(updateMessage, sizeof(updateMessage), "Update check unavailable");
            break;
        case FirmwareUpdateState::Failed:
            snprintf(updateMessage, sizeof(updateMessage), "Firmware installation failed");
            break;
        case FirmwareUpdateState::Idle:
            snprintf(updateMessage, sizeof(updateMessage), "Tap Check Updates to check now");
            break;
        }
    }
    display.drawString(updateMessage, 12, 137);
    if (available && update.latestReleaseDate[0] && !firmwareUpdateTouchMessage[0]) {
        char date[26];
        snprintf(date, sizeof(date), "Released %.2s.%.2s.%.2s",
                 update.latestReleaseDate + 8, update.latestReleaseDate + 5,
                 update.latestReleaseDate + 2);
        display.drawString(date, 12, 152);
    }
    display.clearClipRect();

#endif
    if (restoreConfirmationVisible || wifiResetConfirmationVisible || restartConfirmationVisible || sdEjectConfirm) {
        drawSettingsConfirmation(restartConfirmationVisible);
    } else if (firmwareInstallConfirmationVisible) {
        if (board::amoled) drawSettingsConfirmation(false);
        else drawFirmwareInstallConfirmation();
    }
}

void refreshFirmwareUpdateDisplay() {
#ifdef H705_USB
    static FirmwareUpdateState previous = FirmwareUpdateState::Idle;
    const auto state = getFirmwareUpdateSnapshot().state;
    if (state != previous) {
        if (state == FirmwareUpdateState::UpToDate)
            showBriefUpdateLabel(UpdateLabel::None);
        if (state == FirmwareUpdateState::Failed || state == FirmwareUpdateState::CheckUnavailable)
            showBriefUpdateLabel(UpdateLabel::Error);
        previous = state;
    }
    if (currentScreen == SCREEN_WIFI_SETUP && wifiCredentialsConfigured &&
        !wifiResetConfirmationVisible && !restoreConfirmationVisible &&
        !restartConfirmationVisible && !sdEjectConfirm && !firmwareInstallConfirmationVisible &&
        drawnUpdateLabel != updateButtonLabel(state))
        drawWiFiSetupScreen();
#else
    if (currentScreen != SCREEN_WIFI_SETUP || wifiResetConfirmationVisible ||
        restoreConfirmationVisible || restartConfirmationVisible || sdEjectConfirm) return;

    static bool hasPreviousState = false;
    static FirmwareUpdateState previousState = FirmwareUpdateState::Idle;
    static char previousVersion[sizeof(firmwareUpdate.latestVersion)] = "";
    static char previousMessage[sizeof(firmwareUpdate.message)] = "";
    const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
    if (hasPreviousState && update.state == previousState &&
        strcmp(update.latestVersion, previousVersion) == 0 &&
        strcmp(update.message, previousMessage) == 0) {
        return;
    }

    hasPreviousState = true;
    previousState = update.state;
    snprintf(previousVersion, sizeof(previousVersion), "%s",
             update.latestVersion);
    snprintf(previousMessage, sizeof(previousMessage), "%s", update.message);
    firmwareUpdateTouchMessage[0] = '\0';
    drawWiFiSetupScreen();
#endif
}

// ==========================================
// SCREEN TOGGLE
// ==========================================
void toggleScreen() {
    if (!wifiCredentialsConfigured) {
        drawWiFiSetupScreen();
        return;
    }

    if (currentScreen == SCREEN_MAIN) {

        recordSerialDiagnostic("[Touch] Opening menu");
        drawMenuScreen();

    } else if (currentScreen == SCREEN_MENU && (sdMusicAvailable || (board::amoled && sdCardReady))) {
        drawSdBrowserScreen();
    } else if (currentScreen == SCREEN_MENU || currentScreen == SCREEN_SD_BROWSER) {
        drawWiFiSetupScreen();

    } else {

        wifiResetConfirmationVisible = false;
        sdEjectConfirm = false;
        wifiResetFailed = false;
        restartConfirmationVisible = false;
        firmwareInstallConfirmationVisible = false;
        restoreConfirmationVisible = false;
        if (radioIsPlaying()) {
            recordSerialDiagnostic("[Touch] Returning to radio");
            drawMainScreen();
        } else {
            recordSerialDiagnostic("[Touch] Returning to radio selection");
            drawMenuScreen();
        }
    }
}

// ==========================================
// TOUCH INITIALIZATION
// ==========================================
#ifdef H705_USB
// Same 100 kHz transactions as the H705 calibration sketch.
constexpr uint8_t h705Address = 0x15;
// GPIO21 only signals new data. Keep Wire and gesture processing on loopTask.
static portMUX_TYPE touchEdgeMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t touchEdges = 0;
static uint32_t handledEdges = 0, touchReads = 0, missedEdges = 0;
static bool touchPollOnly = false, retryTouchRead = false;
static void ARDUINO_ISR_ATTR signalH705Touch() {
    portENTER_CRITICAL_ISR(&touchEdgeMux);
    ++touchEdges;
    portEXIT_CRITICAL_ISR(&touchEdgeMux);
}

static uint32_t touchEdgeCount() {
    portENTER_CRITICAL(&touchEdgeMux);
    const uint32_t count = touchEdges;
    portEXIT_CRITICAL(&touchEdgeMux);
    return count;
}

static bool h705TrackContact() {
    return touchGate.down || touchGate.idleNeeded || settingsTap.down ||
           menuTouchActive || volumeDragging || menuIgnoreTouchUntilRelease || retryTouchRead;
}

static uint32_t h705ScanInterval() {
    if (h705TrackContact()) return touchScanIntervalMs();
    if (touchEdgeCount() != handledEdges) return 0;
    return touchPollOnly ? touchScanIntervalMs() : 60;
}
bool readH705Registers(uint8_t reg, uint8_t* bytes, size_t count) {
    Wire.beginTransmission(h705Address);
    Wire.write(reg);
    if (Wire.endTransmission(false) || Wire.requestFrom(h705Address, count) != count)
        return false;
    for (size_t i = 0; i < count; ++i) bytes[i] = Wire.read();
    return true;
}

bool startH705Touch() {
    uint8_t chip;
    if (!readH705Registers(0xA7, &chip, 1) || chip != 0xB5) return false;
    Wire.beginTransmission(h705Address);
    Wire.write(0xFE);
    Wire.write(0x01); // Disable automatic sleep for polling.
    return Wire.endTransmission() == 0;
}

bool readH705Touch(TouchPoints& points) {
    uint8_t b[5];
    if (!readH705Registers(0x02, b, sizeof b)) return false;
    if (!b[0]) return true;
    if ((b[0] & 15) != 1) return false;
    const int x = ((b[1] & 15) << 8) | b[2];
    const int y = ((b[3] & 15) << 8) | b[4];
    if (x == board::HOME_X && y == board::HOME_Y) homePending = true;
    else points.addPoint(x, y);
    return true;
}
#endif

void initTouch() {

    recordSerialDiagnostic("[Touch] Initializing...");

#ifdef H705_USB
    Wire.begin(board::TOUCH_SDA, board::TOUCH_SCL, 100000);
    pinMode(board::TOUCH_IRQ, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(board::TOUCH_IRQ), signalH705Touch, FALLING);
    touchInitialized = startH705Touch();
    recordSerialDiagnostic(touchInitialized ? "[Touch] CST816T direct I2C ready" :
                                               "[Touch] Waiting for CST816T");
#else
    touch.setPins(board::TOUCH_RST, board::TOUCH_IRQ);

    // The T-Display-S3 usually uses CST816; CST328 is the fallback
    touchInitialized = touch.begin(
        Wire,
        CST816_SLAVE_ADDRESS,
        board::TOUCH_SDA,
        board::TOUCH_SCL
    );

    // Try CST328 family if CST816 was not detected
    if (!touchInitialized) {

        touchInitialized = touch.begin(
            Wire,
            CST328_SLAVE_ADDRESS,
            board::TOUCH_SDA,
            board::TOUCH_SCL
        );
    }

    if (!touchInitialized) {
        recordSerialDiagnostic("[Touch] Controller NOT found");
        return;
    }

    recordSerialDiagnostic(
        "[Touch] Controller: %s\n",
        touch.getModelName()
    );

    // Coordinate from LilyGO example
    touch.setCenterButtonCoordinate(board::HOME_X, board::HOME_Y);

    touch.setHomeButtonCallback(
        onHomeButton, nullptr
    );

    // Required for regular polling on CST816
    touch.disableAutoSleep();

    recordSerialDiagnostic("[Touch] Ready");
#endif
}

// ==========================================
// TOUCH MONITORING
// ==========================================
void selectRadio(size_t stationIndex) {
    if (stationIndex >= radioStationCount) return;
    if (sdPlaybackActive && audioInitialized) stopPlayerAudio();
    mainShowsSd = false;
    sdPaused = false;

    radioPlaybackStopped = false;
    sdPlaybackActive = false;
    sdArtwork.reset();
    const bool sameStation =
        selectedStationIndex >= 0 &&
        static_cast<size_t>(selectedStationIndex) < radioStationCount &&
        radioStations[selectedStationIndex].id == radioStations[stationIndex].id;
    requestedStationIndex = stationIndex;
    radioPlaybackScreenPending = false;
    if (sameStation && radioIsPlaying()) {
        drawMainScreen();
        return;
    }
    if (audioInitialized) {
        const uint8_t volume = radioStations[stationIndex].volume;
        requestRadioStream(nullptr);
        requestRadioVolume(volume);
        playbackState.volume = volume;
        drawVolumeLevel();
    }

    menuMotionActive = false;
    menuSnapActive = false;
    resetCodecBadge();
    selectedStationIndex = -1;
    radioStartup = {};
    trackArtist[0] = '\0';
    trackTitle[0] = '\0';
    streamStationName[0] = '\0';

    if (!audioInitialized) setRadioStatus(audioUnavailable);
    else if (!wifiConnected) setRadioStatus("Waiting for WiFi");
    else setRadioStatus("Connecting to radio");
    drawMainScreen();

    portENTER_CRITICAL(&audioInfoMux);
    pendingStationNameUpdate = false;
    pendingStreamTitleUpdate = false;
    portEXIT_CRITICAL(&audioInfoMux);

    recordSerialDiagnostic("[Radio] Selected: %s\n",
                  radioStations[stationIndex].name);
}

void rearmSdSlot() {
    sdEjected = sdSuspect = false;
    cardState = CardState::Absent;
    sdNextCheck = millis();
    if (currentScreen == SCREEN_WIFI_SETUP) drawWiFiSetupScreen();
}

void handleWiFiSetupPress(uint16_t screenX, uint16_t screenY) {
#ifdef H705_USB
    // Exclude the LCD-only SD control when no dialog is open.
    if (!restartConfirmationVisible && !wifiResetConfirmationVisible &&
        !restoreConfirmationVisible && !firmwareInstallConfirmationVisible && !sdEjectConfirm &&
        (screenY < WIFI_SETUP_BUTTON_Y || screenY >= WIFI_SETUP_BUTTON_Y + SETTINGS_BUTTON_HEIGHT))
        return;
#endif
    const auto buttonHit = [&](int left) {
        const int x = int(screenX) - left, y = int(screenY) - WIFI_SETUP_BUTTON_Y;
        if (x < 0 || x >= SETTINGS_BUTTON_WIDTH || y < 0 || y >= SETTINGS_BUTTON_HEIGHT)
            return false;
        if (!board::amoled) return true;
        constexpr int r = 14; // drawSettingsButton corner radius
        const int dx = x - constrain(x, r, SETTINGS_BUTTON_WIDTH - 1 - r);
        const int dy = y - constrain(y, r, SETTINGS_BUTTON_HEIGHT - 1 - r);
        return dx * dx + dy * dy <= r * r;
    };
    const bool cancelPressed = confirmation::cancelHit.contains(screenX, screenY);
    const bool confirmPressed = confirmation::confirmHit.contains(screenX, screenY);
    recordSerialDiagnostic("[Touch] Wi-Fi screen press x=%u y=%u dialog=%u\n",
                  screenX, screenY, wifiResetConfirmationVisible);

#ifdef H705_USB
    if (restoreConfirmationVisible) {
        if (!cancelPressed && !confirmPressed) return;
        restoreConfirmationVisible = false;
        if (confirmPressed) {
            expireSdUpload(millis());
            bool removed = true;
            StationList defaults;
            if (!sdUpload.id && !audioInitialized && radioIconCacheReady &&
                (defaults = createDefaultRadioStations()) && restoreStationList(defaults, removed)) {
                maintenanceRestartAt = millis() + 1000;
                strlcpy(firmwareUpdateTouchMessage, removed ? "Stations restored. Restarting..." :
                    "Restored with artwork errors. Restarting...", sizeof(firmwareUpdateTouchMessage));
            } else strlcpy(firmwareUpdateTouchMessage, "Could not restore stations", sizeof(firmwareUpdateTouchMessage));
        }
        drawWiFiSetupScreen();
        return;
    }
    if (!sdEjectConfirm && !firmwareInstallConfirmationVisible &&
        !restartConfirmationVisible && !wifiResetConfirmationVisible && buttonHit(RESTORE_BUTTON_X)) {
        restoreConfirmationVisible = true;
        drawWiFiSetupScreen();
        return;
    }
#endif
    if (sdEjectConfirm) {
        if (!cancelPressed && !confirmPressed) return;
        sdEjectConfirm = false;
        if (confirmPressed && sdCardReady && !sdUpload.id && !sdSuspect &&
            (!sdPlaybackActive || sdPlaybackId == sdConfirmTrack)) removeSdMedia(true);
        else drawWiFiSetupScreen();
        return;
    }

    if (restartConfirmationVisible) {
        if (cancelPressed) {
            restartConfirmationVisible = false;
            drawWiFiSetupScreen();
        } else if (confirmPressed) {
            restartConfirmationVisible = false;
            expireSdUpload(millis());
            if (sdUpload.id) {
                snprintf(firmwareUpdateTouchMessage, sizeof(firmwareUpdateTouchMessage),
                         "Finish or cancel the SD upload first");
                drawWiFiSetupScreen();
                return;
            }
            stopPlayback();
            saveStationVolumesIfDue(millis());
            display.fillRect(0, CONTENT_Y, board::UI_WIDTH, board::UI_HEIGHT - CONTENT_Y, TFT_BLACK);
            display.setTextColor(TFT_WHITE, TFT_BLACK);
            display.drawString("Restarting ESP...", 10, 70);
            markDisplayDirty();
            maintenanceRestartAt = millis() + 750;
        }
        return;
    }

    if (wifiResetConfirmationVisible) {
        if (cancelPressed) {
            recordSerialDiagnostic("[Touch] Wi-Fi reset cancelled");
            wifiResetConfirmationVisible = false;
            wifiResetFailed = false;
            drawWiFiSetupScreen();
        } else if (confirmPressed) {
            recordSerialDiagnostic("[Touch] Wi-Fi reset confirmed");
            if (eraseSavedWiFiCredentials()) {
                recordSerialDiagnostic("[WiFi] Credentials erased; rebooting");
                display.fillScreen(TFT_BLACK);
                display.setTextColor(TFT_WHITE, TFT_BLACK);
                display.drawString("Wi-Fi reset; rebooting", 10, 70);
#ifdef H705_USB
                display.present(true);
#endif
                delay(500);
                ESP.restart();
            } else {
                wifiResetFailed = true;
                drawWiFiSetupScreen();
            }
        } else {
            recordSerialDiagnostic("[Touch] Wi-Fi dialog press outside buttons");
        }
        return;
    }

    if (firmwareInstallConfirmationVisible) {
        if (board::amoled ? cancelPressed :
            (screenY >= 112 && screenY < 157 && screenX >= 28 && screenX < 154)) {
#ifdef H705_USB
            updateDismissed = true;
            briefLabel = UpdateLabel::Check;
#endif
            firmwareInstallConfirmationVisible = false;
            drawWiFiSetupScreen();
        } else if (board::amoled ? confirmPressed :
                   (screenY >= 112 && screenY < 157 && screenX >= 166 && screenX < 292)) {
            firmwareInstallConfirmationVisible = false;
            bool memoryLimited = false;
            if (!queueFirmwareUpdateInstall(memoryLimited)) {
#ifdef H705_USB
                showBriefUpdateLabel(UpdateLabel::Error);
#endif
                snprintf(firmwareUpdateTouchMessage,
                         sizeof(firmwareUpdateTouchMessage),
                         "%s", memoryLimited ? "Low RAM. Retry installation later" :
                         "Could not start firmware installation");
                drawWiFiSetupScreen();
            }
        }
        return;
    }

    if (!board::amoled && screenY >= 31 && screenY < 57 && screenX >= 192 && screenX < 314) {
        if (cardState == CardState::Ejected && !sdJobPending) rearmSdSlot();
        else if (sdUpload.id) showSdNotice("Finish or cancel upload first");
        else if (sdCardReady && !sdSuspect) {
            if (sdPlaybackActive) {
                sdEjectConfirm = true;
                sdConfirmTrack = sdPlaybackId;
                drawWiFiSetupScreen();
            } else removeSdMedia(true);
        }
        return;
    }
    if (buttonHit(WIFI_RESET_BUTTON_X)) {
        recordSerialDiagnostic("[Touch] Opening Wi-Fi reset confirmation");
        wifiResetConfirmationVisible = true;
        wifiResetFailed = false;
        drawWiFiSetupScreen();
    } else if (buttonHit(FIRMWARE_UPDATE_BUTTON_X)) {
        const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
        firmwareUpdateTouchMessage[0] = '\0';
#ifdef H705_USB
        if (drawnUpdateLabel == UpdateLabel::Available && update.state == FirmwareUpdateState::Available) {
#else
        if (update.state == FirmwareUpdateState::Available) {
#endif
            firmwareInstallConfirmationVisible = true;
        } else if (update.state != FirmwareUpdateState::Checking &&
                   update.state != FirmwareUpdateState::Installing) {
            struct tm timeInfo;
            bool memoryLimited = false;
            if (!WiFi.isConnected()) {
                snprintf(firmwareUpdateTouchMessage,
                         sizeof(firmwareUpdateTouchMessage),
                         "Connect Wi-Fi to check for updates");
            } else if (!readLocalClock(timeInfo)) {
                snprintf(firmwareUpdateTouchMessage,
                         sizeof(firmwareUpdateTouchMessage),
                         "Wait for time sync before checking");
            } else if (!queueFirmwareUpdateCheck(memoryLimited)) {
                snprintf(firmwareUpdateTouchMessage,
                         sizeof(firmwareUpdateTouchMessage),
                         "%s", memoryLimited ? "Low RAM. Retry update check later" :
                         "Could not start update check");
            }
#ifdef H705_USB
            if (firmwareUpdateTouchMessage[0]) showBriefUpdateLabel(UpdateLabel::Error);
#endif
        }
        drawWiFiSetupScreen();
    } else if (buttonHit(RESTART_BUTTON_X)) {
        restartConfirmationVisible = true;
        drawWiFiSetupScreen();
    }
}

void handleSdBrowserTap(int x, int y, size_t index, bool cardHit) {
    if (y >= CONTENT_Y && y < sdBrowserCardY() && x >= 124 && x < 246 && !sdBrowserLoading) {
        if (x < 164 && sdBrowserOffset) resetSdBrowserFolder(sdBrowserOffset - SD_PAGE_SIZE);
        else if (x >= 206 && touchPage.more()) resetSdBrowserFolder(sdBrowserOffset + SD_PAGE_SIZE);
        else return;
    } else if (x >= 250 && x < 307 && y >= CONTENT_Y && y < sdBrowserCardY() &&
        strcmp(sdBrowserPath, "/") != 0) {
        char* slash = strrchr(sdBrowserPath, '/');
        if (slash == sdBrowserPath) ++slash;
        *slash = '\0';
        resetSdBrowserFolder();
    } else if (cardHit && index < sdBrowserCount) {
        const SdBrowserEntry& entry = sdBrowserEntries.get()[index];
        if (entry.directory) {
            strlcpy(sdBrowserPath, entry.path, sizeof(sdBrowserPath));
            resetSdBrowserFolder();
        } else {
            if (sdPlaybackActive && strcmp(entry.path, sdPlaybackPath) == 0) {
                drawMainScreen();
                return;
            }
            if (!audioInitialized) {
                showSdNotice(audioUnavailable);
                return;
            }
            const char* error = playSdFile(entry.path);
            if (!error || error == SD_RATE_ERROR) return;
            sdBrowserError = error;
        }
    } else {
        return;
    }
    drawSdBrowserScreen();
}

void updateTouch() {

#ifdef H705_USB
    if (!touchInitialized) {
        static uint32_t lastAttempt = 0;
        if (millis() - lastAttempt < 500) return;
        lastAttempt = millis();
        touchInitialized = startH705Touch();
    }
#endif
    if (!touchInitialized) return;
    if (getFirmwareUpdateSnapshot().state == FirmwareUpdateState::Installing) return;

    uint32_t now = millis();

#ifdef H705_USB
    const uint32_t scanMs = h705ScanInterval();
#else
    const uint32_t scanMs = touchScanIntervalMs();
#endif
    if (now - lastTouchCheck < scanMs) {
        return;
    }

    lastTouchCheck = now;

#ifdef H705_USB
    TouchPoints points;
    const uint32_t edges = touchEdgeCount();
    const bool signalled = edges != handledEdges;
    handledEdges = edges;
    const bool tracking = h705TrackContact();
    ++touchReads;
    retryTouchRead = !readH705Touch(points);
    if (retryTouchRead) {
        ++touchGate.invalid;
        settingsTap.released = 0;
        return; // A missing sample is not a release.
    }
    // A new contact found by the safety poll means IRQ cannot be relied on.
    if (!tracking && (homePending || points.hasPoints())) {
        touchPollOnly = !signalled;
        if (!signalled) ++missedEdges;
    }
#else
    // Also triggers the Home callback.
    const TouchPoints& points = touch.getTouchPoints();
#endif

#ifdef H705_USB
    if (currentScreen == SCREEN_WIFI_SETUP && points.hasPoints())
        touchGate.idleNeeded = H705TouchGate::releaseScans;
    if (!touchGate.accept(homePending, points.hasPoints())) {
        homePending = false;
        if (currentScreen != SCREEN_WIFI_SETUP) return;
        if (settingsTap.down) return;
    }
#endif
    if (homePending) {

        if (currentScreen == SCREEN_WIFI_SETUP) {
            recordSerialDiagnostic("[Touch] Wi-Fi screen received home-button event");
        }
        homePending = false;
        menuTouchActive = false;
        wifiSetupTouchActive = false;
        menuIgnoreTouchUntilRelease = points.hasPoints();
        menuMotionActive = false;

        if (now - lastHomeToggle >=
            TOUCH_DEBOUNCE_MS) {

            lastHomeToggle = now;
#ifdef H705_USB
            ++touchGate.toggles;
#endif
            toggleScreen();
        }
        return;
    }

#ifdef H705_USB
    if (points.hasPoints()) {
        const auto& p = points.getPoint(0);
        if (unsigned(p.x) >= board::WIDTH || unsigned(p.y) >= board::HEIGHT) {
            ++touchGate.invalid;
            settingsTap.released = 0;
            return;
        }
        touchGate.lastX = p.x;
        touchGate.lastY = p.y;
    }
#endif
    if (menuIgnoreTouchUntilRelease) {
        if (!points.hasPoints()) {
            menuIgnoreTouchUntilRelease = false;
        }
        return;
    }

    if (currentScreen == SCREEN_WIFI_SETUP) {
        menuTouchActive = false;
        menuMotionActive = false;

        if (!wifiCredentialsConfigured) {
            wifiSetupTouchActive = false;
            return;
        }

#ifdef H705_USB
        if (settingsTap.pressed(points.hasPoints())) {
            const int x = touchGate.lastX, y = touchGate.lastY;
            handleWiFiSetupPress(x, y);
            if (Serial.availableForWrite() >= 96)
                Serial.printf("[Settings] x=%d y=%d restart=%d wifi=%d restore=%d\n",
                              x, y, restartConfirmationVisible, wifiResetConfirmationVisible,
                              restoreConfirmationVisible);
        }
#else
        if (points.hasPoints()) {
            uint16_t screenX;
            uint16_t screenY;
            getScreenTouchPosition(points, screenX, screenY);
            if (!wifiSetupTouchActive) {
                wifiSetupTouchActive = true;
                handleWiFiSetupPress(screenX, screenY);
            }
        } else {
            wifiSetupTouchActive = false;
        }
#endif
        return;
    }

    if (currentScreen == SCREEN_MAIN) {
        menuTouchActive = false;
        menuMotionActive = false;
        if (!points.hasPoints()) {
            volumeDragging = false;
            return;
        }
        uint16_t x, y;
        getScreenTouchPosition(points, x, y);
        if (volumeDragging || (volumePanelOpen && x >= 10 && x < VOLUME_MUTE_TOUCH_LEFT &&
                               y >= 64 && y < 120)) {
            volumeDragging = true;
            const int width = VOLUME_TRACK_RIGHT - VOLUME_TRACK_LEFT;
            const int offset = constrain(static_cast<int>(x) - VOLUME_TRACK_LEFT, 0, width);
            setPlayerVolume((offset * playbackState.volumeSteps + width / 2) / width);
            return;
        }
        menuIgnoreTouchUntilRelease = true;
        if (volumePanelOpen && x >= VOLUME_MUTE_TOUCH_LEFT && x < 312 && y >= 45 && y < 120) {
            setPlayerMute(!playbackState.muted);
        } else if (y >= TRANSPORT_Y && x >= TRANSPORT_LEFT) {
            const int offset = x - TRANSPORT_LEFT;
            if (offset % TRANSPORT_BUTTON_STRIDE >= TRANSPORT_BUTTON_WIDTH) return;
            const int button = offset / TRANSPORT_BUTTON_STRIDE;
            if (button == 4) {
                if (board::amoled && !audioInitialized) { showSdNotice(audioUnavailable); return; }
                volumePanelOpen = !volumePanelOpen;
                drawMainScreen();
            } else if (button == 2) {
                if (canStopPlayback()) {
                    stopPlayback();
                }
            } else if (button == 1) {
                if (sdPlaybackActive) setSdPaused(!sdPaused);
                else if (!mainPlayerCanStart()) return;
                else if (mainShowsSd) playSdFile(sdPlaybackPath);
                else if (radioStationCount) {
                    selectRadio(requestedStationIndex < radioStationCount ? requestedStationIndex : 0);
                }
            } else if (button == 0 || button == 3) {
                navigatePlayback(button == 0 ? -1 : 1);
            }
        }
        return;
    }

    const bool browsingSd = currentScreen == SCREEN_SD_BROWSER;
    float& scroll = browsingSd ? sdBrowserScrollPx : menuScrollPositionPx;

    if (points.hasPoints()) {
        uint16_t screenX;
        uint16_t screenY;
        getScreenTouchPosition(points, screenX, screenY);

        if (!menuTouchActive) {
            menuTouchActive = true;
            menuTouchMoved = false;
            menuMotionActive = false;
            menuSnapActive = false;
            menuScrollVelocity = 0.0f;
            menuTouchStartX = screenX;
            menuTouchStartY = screenY;
            menuTouchLastX = screenX;
            menuTouchStartAt = now;
            menuTouchLastSampleAt = now;
            menuTouchStartScrollPx = scroll;
        } else {
            const int previousX = menuTouchLastX;
            const uint32_t previousSampleAt = menuTouchLastSampleAt;
            const bool dragStarted = !menuTouchMoved &&
                abs(static_cast<int>(screenX) - menuTouchStartX) >=
                    MENU_SWIPE_THRESHOLD;
            if (dragStarted) {
                menuTouchMoved = true;
            }

            if (menuTouchMoved) {
                const float oldPosition = scroll;
                scroll =
                    menuTouchStartScrollPx -
                    (static_cast<int>(screenX) - menuTouchStartX);
                if (browsingSd) scroll = constrain(scroll, 0.0f, maxCarouselScroll(sdBrowserCount));
        else clampMenuScrollPosition();

                const uint32_t elapsed = dragStarted
                    ? now - menuTouchStartAt
                    : now - previousSampleAt;
                if (elapsed) {
                    const float sampleVelocity =
                        (scroll - oldPosition) / elapsed;
                    menuScrollVelocity =
                        menuScrollVelocity * 0.35f +
                        sampleVelocity * 0.65f;
                }
                if (scroll == oldPosition) {
                    menuScrollVelocity = 0.0f;
                }
                if (static_cast<int>(scroll) != static_cast<int>(oldPosition)) {
                    if (browsingSd) drawSdBrowserScreen();
                    else drawMenuCarousel();
                }
            }

            menuTouchLastX = screenX;
            menuTouchLastSampleAt = now;
        }
        return;
    }

    if (menuTouchActive) {
        menuTouchActive = false;

        if (menuTouchMoved) {
            menuMotionActive = true;
            menuSnapActive = false;
            menuMotionLastAt = now;
        } else {
            // Split the gap between adjacent AMOLED logos at its midpoint.
            const int pad = board::amoled ? (MENU_CARD_STRIDE - RADIO_CARD_SIZE) / 2 : 0;
            const float contentX = int(menuTouchStartX) - MENU_CARD_X + pad + scroll;
            const size_t index = contentX >= 0 ? static_cast<size_t>(contentX / MENU_CARD_STRIDE) : 0;
            const int cardY = browsingSd ? sdBrowserCardY() : MENU_CARD_Y;
            const int cardSize = browsingSd ? MENU_CARD_SIZE : RADIO_CARD_SIZE;
            const bool cardHit = menuTouchStartX >= MENU_CARD_X - pad && contentX >= 0 &&
                static_cast<int>(contentX) % MENU_CARD_STRIDE < cardSize + 2 * pad &&
                menuTouchStartY >= cardY &&
                menuTouchStartY < (board::amoled ? board::UI_HEIGHT : cardY + cardSize + (browsingSd ? 30 : 0));
            if (browsingSd) handleSdBrowserTap(menuTouchStartX, menuTouchStartY, index, cardHit);
            else if (cardHit && index < radioStationCount) selectRadio(index);
        }
    }
}

void updateMenuMotion(uint32_t now) {
    if (!menuMotionActive) return;
    const bool browsingSd = currentScreen == SCREEN_SD_BROWSER;
    float& scroll = browsingSd ? sdBrowserScrollPx : menuScrollPositionPx;
    if ((!browsingSd && currentScreen != SCREEN_MENU) || menuTouchActive) {
        menuMotionActive = false;
        return;
    }
    if (now - menuMotionLastAt < MENU_MOTION_FRAME_MS) return;

    uint32_t elapsed = now - menuMotionLastAt;
    menuMotionLastAt = now;
    if (elapsed > 50) elapsed = 50;

    const int oldScrollPx = static_cast<int>(scroll);
    if (!menuSnapActive) {
        const float proposedPosition =
            scroll + menuScrollVelocity * elapsed;
        scroll = proposedPosition;
        if (browsingSd) scroll = constrain(scroll, 0.0f, maxCarouselScroll(sdBrowserCount));
        else clampMenuScrollPosition();
        if (scroll != proposedPosition) {
            menuScrollVelocity = 0.0f;
        } else {
            menuScrollVelocity *= std::exp(
                -static_cast<float>(elapsed) / 220.0f);
        }

        if (fabsf(menuScrollVelocity) < 0.06f) {
            const float maxScroll = maxCarouselScroll(browsingSd ? sdBrowserCount : radioStationCount);
            menuSnapTargetPx = static_cast<float>(
                static_cast<int>(
                    scroll / MENU_CARD_STRIDE + 0.5f) *
                MENU_CARD_STRIDE);
            if (menuSnapTargetPx > maxScroll) {
                menuSnapTargetPx = maxScroll;
            }
            menuSnapActive = true;
        }
    } else {
        const float distance = menuSnapTargetPx - scroll;
        scroll += distance *
            (1.0f - std::exp(-static_cast<float>(elapsed) / 90.0f));
        if (fabsf(distance) < 0.5f) {
            scroll = menuSnapTargetPx;
            menuMotionActive = false;
        }
        if (browsingSd) scroll = constrain(scroll, 0.0f, maxCarouselScroll(sdBrowserCount));
        else clampMenuScrollPosition();
    }

    if (static_cast<int>(scroll) != oldScrollPx) {
        if (browsingSd) drawSdBrowserScreen();
        else drawMenuCarousel();
    }
}

// ==========================================
// WIFI INITIALIZATION
// ==========================================
const char* bootReason() {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON: return "Power-on";
        case ESP_RST_EXT: return "External reset";
        case ESP_RST_SW: return "Software restart";
        case ESP_RST_PANIC: return "Panic";
        case ESP_RST_BROWNOUT: return "Brownout";
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT: return "Watchdog";
        case ESP_RST_DEEPSLEEP: return "Deep sleep";
        default: return "Other";
    }
}

void connectSavedWiFi() {
    ++wifiAttempts;
    // Set the preference before the asynchronous STA_START callback reads it.
    if (!WiFi.setSleep(false)) recordSerialDiagnostic("[WiFi] Sleep setting failed");
    if (!WiFi.mode(WIFI_STA)) {
        wifiStartFailed = true;
        recordSerialDiagnostic("[WiFi] Station mode failed");
    } else {
        const auto status = WiFi.begin(configuredWiFiSSID, configuredWiFiPassword);
        wifiStartFailed = status == WL_CONNECT_FAILED || status == WL_NO_SHIELD;
        recordSerialDiagnostic("[WiFi] Start #%lu: %s (status %d)",
            static_cast<unsigned long>(wifiAttempts),
            wifiStartFailed ? "failed" : "requested", int(status));
    }
    lastWifiAttempt = millis();
}

void initWiFi() {

    recordSerialDiagnostic("[Boot] %s (%d)", bootReason(), int(esp_reset_reason()));

    loadDeviceHostname();
    WiFi.persistent(false);
    WiFi.onEvent(onWifiEvent);
    if (!WiFi.setHostname(deviceHostname)) {
        recordSerialDiagnostic("[WiFi] Could not set hostname: %s\n",
                      deviceHostname);
    }
    WiFi.setAutoReconnect(false);

    if (wifiCredentialsConfigured) connectSavedWiFi();
}

// ==========================================
// NTP MONITORING
// ==========================================
void printNtpSync(const char* event, const NtpSyncRecord& sync) {
    struct tm utc;
    char timestamp[32];
    gmtime_r(&sync.time, &utc);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S UTC", &utc);
    recordSerialDiagnostic("[NTP] %s #%lu at %s from %s\n", event,
                  static_cast<unsigned long>(sync.count), timestamp, sync.server);
}

void onNtpSync(struct timeval* tv) {
    // This callback runs inside lwIP's receive handler for the accepted reply.
    NtpSyncRecord sync = {};
    sync.time = tv->tv_sec;
    const char* hostname = nullptr;
    if (ip_current_netif()) {
        const ip_addr_t* peer = ip_current_src_addr();
        ipaddr_ntoa_r(peer, sync.peerIp, sizeof(sync.peerIp));
        for (size_t i = 0; i < NTP_SERVER_COUNT; ++i) {
            const ip_addr_t* configured = esp_sntp_getserver(i);
            if (configured && ip_addr_cmp(peer, configured)) {
                // Multiple pool names can resolve to the same address.
                if (hostname) {
                    hostname = nullptr;
                    break;
                }
                hostname = esp_sntp_getservername(i);
            }
        }
    }
    const char* address = sync.peerIp[0] ? sync.peerIp : "unknown address";
    if (hostname && strcmp(hostname, address) != 0) {
        snprintf(sync.server, sizeof(sync.server), "%s (%s)", hostname, address);
    } else {
        snprintf(sync.server, sizeof(sync.server), "%s", address);
    }
    portENTER_CRITICAL(&ntpSyncMux);
    sync.count = lastNtpSync.count + 1;
    lastNtpSync = sync;
    portEXIT_CRITICAL(&ntpSyncMux);
}

// ==========================================
// WIFI MONITORING
// ==========================================
void updateWiFi() {

    uint32_t now = millis();

    if (wifiProvisioningConnectPending &&
        static_cast<int32_t>(now - wifiProvisioningConnectAt) >= 0) {
        wifiProvisioningConnectPending = false;
        const bool ready = WiFi.mode(WIFI_AP_STA);
        if (ready) WiFi.disconnect(false, false);
        const auto status = ready ? WiFi.begin(pendingWiFiSSID, pendingWiFiPassword)
                                  : WL_CONNECT_FAILED;
        if (status == WL_CONNECT_FAILED || status == WL_NO_SHIELD) {
            pendingWiFiPassword[0] = '\0';
            wifiProvisioningError = "Could not start Wi-Fi connection. Try again.";
            WiFi.mode(WIFI_AP);
            recordSerialDiagnostic("[WiFi] Setup connection failed to start (%d)", int(status));
            return;
        }
        wifiProvisioningConnectInProgress = true;
        wifiProvisioningConnectStartedAt = now;
        lastWifiAttempt = now;
        recordSerialDiagnostic("[WiFi] Connecting to configured network: %s\n",
                      pendingWiFiSSID);
    }

    if (wifiProvisioningRestartAt &&
        static_cast<int32_t>(now - wifiProvisioningRestartAt) >= 0) {
        recordSerialDiagnostic("[WiFi] Setup successful; rebooting to use saved network");
        delay(100);
        ESP.restart();
    }

    const bool changed = wifiStateChanged.exchange(false);
    if (!changed && now - lastWifiCheck < 1000) {
        return;
    }

    lastWifiCheck = now;

    bool connected = WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress();
    if (wifiProvisioningConnectInProgress) {
        if (connected) {
            if (storeWiFiCredentials(pendingWiFiSSID, pendingWiFiPassword)) {
                wifiProvisioningRestartAt = now + 3000;
                recordSerialDiagnostic("[WiFi] Credentials saved; restarting in 3 seconds");
            } else {
                wifiProvisioningError = "Connected, but saving Wi-Fi credentials failed. Try again.";
            }
        } else if (now - wifiProvisioningConnectStartedAt >= WIFI_CONNECT_TIMEOUT_MS) {
            wifiProvisioningError = "Connection failed. Check the network and password and try again.";
        } else {
            return;
        }
        wifiProvisioningConnectInProgress = false;
        pendingWiFiPassword[0] = '\0';
        if (wifiProvisioningError) {
            WiFi.disconnect(false, false);
            WiFi.mode(WIFI_AP);
            connected = false;
            recordSerialDiagnostic("%s", wifiProvisioningError);
        }
    }

    if (connected && (changed || !wifiConnected) && !wifiAPActive) {
        wifiStartFailed = false;
        wifi_ps_type_t ps;
        wifiPowerSaveOff = esp_wifi_get_ps(&ps) == ESP_OK && ps == WIFI_PS_NONE;
        if (!wifiPowerSaveOff) {
            wifiPowerSaveOff = WiFi.setSleep(false) &&
                esp_wifi_get_ps(&ps) == ESP_OK && ps == WIFI_PS_NONE;
        }
        recordSerialDiagnostic("[WiFi] Channel %d, %d dBm, sleep %s",
            WiFi.channel(), int(WiFi.RSSI()), wifiPowerSaveOff ? "off" : "unverified");
    }
    if (connected != wifiConnected) {

        wifiConnected = connected;

        if (connected) {

            recordSerialDiagnostic(
                "[WiFi] Connected: %s\n",
                WiFi.localIP().toString().c_str()
            );
            recordSerialDiagnostic(
                "[Web] Open http://%s/ to edit radios\n",
                WiFi.localIP().toString().c_str()
            );

            recordSerialDiagnostic(
                "[WiFi] Hostname: %s\n",
                WiFi.getHostname()
            );

            if (!wifiAPActive) {
                if (radioStartup.established) radioStartup.waiting = false;
                if (!sdPlaybackActive && requestedStationIndex == NO_STATION && audioInitialized) {
                    setRadioStatus(radioStationCount ? "Select a station" : "No radios configured");
                }
            }

        } else {
            recordSerialDiagnostic("[WiFi] Connection lost");
            recordSerialDiagnostic("[NTP] Waiting for Wi-Fi to reconnect");
            lastWifiAttempt = now - WIFI_RETRY_MS;
            // Keep decoding buffered radio audio while Wi-Fi reconnects.
            if (!sdPlaybackActive && !radioPlaybackStopped && !playbackState.running) {
                setRadioStatus("Waiting for WiFi");
            }
        }

        drawClock();
        drawWifiStatus();
        lastWifiDraw = now;
    }

    updateNetworkClock();

    if (now - lastWifiDraw >= 5000) {
        lastWifiDraw = now;
        drawWifiStatus();
    }

    if (!connected &&
        !wifiAPActive &&
        wifiCredentialsConfigured &&
        now - lastWifiAttempt >= WIFI_RETRY_MS) {
        // The Arduino driver may already be retrying. Unlike WiFi.begin(),
        // esp_wifi_connect() doesn't tear down a recovering association.
        if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress()) return;
        if (wifiStartFailed || !(WiFi.getMode() & WIFI_STA)) {
            connectSavedWiFi();
        } else {
            ++wifiAttempts;
            lastWifiAttempt = now;
            const esp_err_t result = esp_wifi_connect();
            recordSerialDiagnostic("[WiFi] Reconnect: %s", esp_err_to_name(result));
            // Allow a pending connection one retry interval before reinitializing.
            wifiStartFailed = result != ESP_OK;
        }
        drawClock();
    }
}

// ==========================================
// AUDIO INITIALIZATION
// ==========================================
#ifndef H705_USB
bool initAudio() {
    if (!startAudioPlaybackTask()) {
        recordSerialDiagnostic("[Audio] Could not start playback task");
        setRadioStatus("Audio task initialization failed");
        return false;
    }
    bool initialized = false;
    runAudioCommand([&initialized](Audio& audio) {
        Audio::audio_info_callback = onAudioInfo;
        audio.settings.IIR_FILTER = false;
        // 480 stereo frames fit in one DMA descriptor at 32 bits per slot.
        // Sixteen descriptors give native 96 kHz playback about 80 ms.
        audio.settings.DMA_FRAME_NUM = 480;
        initialized = audio.setPinout(board::PIN_BCLK, board::PIN_LRCK, board::PIN_SDATA, board::PIN_MCLK);
        if (initialized) {
            audio.setAudioTaskCore(1);
            audio.setOutputSampleRate(Audio::SR_48000);
            audio.setVolume(15);
        }
    });
    audioInitialized = initialized;
    playbackState = audioPlaybackState();

    if (audioInitialized) {
        recordSerialDiagnostic("[I2S] Radio audio output initialized");
        setRadioStatus("I2S ready; waiting for WiFi");

    } else {
        recordSerialDiagnostic("[I2S] Radio audio output initialization failed");
        setRadioStatus("I2S initialization failed");
    }

    return audioInitialized;
}

#endif

void submitSdJob(SdMedia::Job job) {
    sdJobPending = true;
    SdMedia::submit(job);
}

void initSdCard() {
    sdGeneration = esp_random();
    sdWorkerReady = SdMedia::begin(board::PIN_SD_CS, board::PIN_SD_CLK, board::PIN_SD_MISO, board::PIN_SD_MOSI);
    if (!sdWorkerReady) {
        cardState = CardState::Error;
        sdLastEvent = "SD task unavailable";
        return;
    }
    cardState = CardState::Probing;
    submitSdJob(SdMedia::Job::Probe);
}

void sdEvent(const char* text) {
    sdLastEvent = text;
    recordSerialDiagnostic("[SD] %s", text);
    showSdNotice(text);
    if (currentScreen == SCREEN_WIFI_SETUP) drawWiFiSetupScreen();
}

bool checkSdIdentity() {
    if (!sdCardReady) return false;
    if (SdMedia::matches(sdIdentity)) {
        sdSuspect = false;
        return true;
    }
    ++sdCheckFailures;
    sdSuspect = true;
    sdNextCheck = millis() + 150;
    return false;
}

// The only path to SD.end(). First revoke the session and close every FS
// handle, including the virtual ALAC source owned by the audio task.
void removeSdMedia(bool eject) {
    if (!sdCardReady || sdJobPending) return;
    sdCardReady = false;
    cardState = CardState::Removing;
    sdSuspect = sdEjectConfirm = false;
    sdEjected = eject;
    ++sdContentsVersion;
    cancelSdNavigation();
    if (sdPlaybackActive) {
        stopPlayback();
    }
    sdPlaybackName[0] = sdPlaybackPath[0] = 0;
    sdArtwork.reset();
    sdArtworkSize = 0;
    sdPcmFormat = {};
    sdIndexDirectory.close();
    sdMusicSearch.clear();
    sdIndexEntries.reset();
    sdIndexFolders.reset();
    sdIndexFolderCount = 0;
    sdIndexScanningFolder = SD_INDEX_UNUSED;
    sdRootPending = sdIndexing = sdMusicAvailable = false;
    touchPage.clear();
    for (auto& page : webPages) page.clear();
    sdBrowserEntries.reset();
    sdBrowserCapacity = sdBrowserCount = sdBrowserOffset = 0;
    sdBrowserScrollPx = 0;
    sdBrowserLoading = false;
    sdBrowserError = nullptr;
    strcpy(sdBrowserPath, "/");
    // Never unlink the old card's partial file on a replacement card.
    if (sdUpload.id && sdIdentity && !sdUpload.cleanupPending && sdUpload.token[0]) {
        interruptedUpload = sdUpload;
        interruptedIdentity = sdIdentity;
    }
    sdUpload = {};
    lastCompletedSdUpload = {};
    sdUploadChunk.reset();
    sdUploadChunkComplete = false;
    sdUploadChunkSize = 0;
    sdIdentity = sdCardBytes = sdTotalBytes = sdUsedBytes = sdSpiMHz = 0;
    if (currentScreen == SCREEN_SD_BROWSER) {
        menuMotionActive = menuTouchActive = menuSnapActive = false;
        if (radioIsPlaying()) drawMainScreen();
        else drawMenuScreen();
    } else if (currentScreen == SCREEN_MAIN && mainShowsSd) drawMainScreen();
    sdEvent(eject ? "Ejecting SD card..." : "SD card removed");
    submitSdJob(SdMedia::Job::Unmount);
}

void handleSdEject() {
    if (rejectDuringFirmwareInstall()) return;
    if (wifiAPActive || !wifiCredentialsConfigured || radioWebServer.header("X-SD-Write") != "1") {
        sendJsonError(403, "Use the SD player to eject");
        return;
    }
    if (radioWebServer.arg("mount") == "1" && cardState == CardState::Ejected &&
        radioWebServer.arg("generation") == String(sdGeneration)) {
        rearmSdSlot();
        sendPlayerState();
        return;
    }
    if (!matchesSdSession() || sdUpload.id ||
        (sdPlaybackActive && radioWebServer.arg("track") != String(sdPlaybackId))) {
        sendJsonError(409, "Card or playback changed, or an upload is active");
        return;
    }
    removeSdMedia(true);
    sendPlayerState();
}

void updateSdMedia(uint32_t now) {
    if (!sdWorkerReady) return;
    using namespace SdMedia;
    const uint32_t period = playbackState.running && !sdPlaybackActive ? 5000 : 2000;
    if (sdJobPending) {
        Info info;
        if (!poll(info)) return;
        sdJobPending = false;
        sdMountAttempts += info.attempts;
        sdNextCheck = now + period;
        switch (info.result) {
            case Result::Unmounted:
                cardState = sdEjected ? CardState::Ejected : CardState::Absent;
                if (sdEjected) sdEvent("Safe to remove SD card");
                else sdNextCheck = now + 250;
                break;
            case Result::Absent:
                // Require two consecutive misses before rearming an ejected slot.
                if (sdEjected && !sdSuspect) {
                    sdSuspect = true;
                    sdNextCheck = now + 200;
                    break;
                }
                if (sdEjected) {
                    sdLastEvent = "SD card removed";
                    cardState = CardState::Absent;
                    if (currentScreen == SCREEN_WIFI_SETUP) drawWiFiSetupScreen();
                }
                sdSuspect = sdEjected = false;
                cardState = CardState::Absent;
                break;
            case Result::Present:
                sdSuspect = false;
                if (!sdEjected) {
                    cardState = CardState::Mounting;
                    sdNextCheck = now;
                }
                break;
            case Result::Failed:
                if (cardState != CardState::Error) sdEvent("SD card mount failed");
                cardState = CardState::Error;
                sdNextCheck = now + 10000;
                break;
            case Result::Mounted:
                sdIdentity = info.identity;
                sdSpiMHz = info.hz / 1000000;
                sdCardBytes = info.capacity;
                sdTotalBytes = info.total;
                sdUsedBytes = info.used;
                if (!++sdGeneration) ++sdGeneration;
                ++sdContentsVersion;
                sdCardReady = true;
                cardState = CardState::Ready;
                // No synchronous directory walk on insertion.
                if (ESP.getFreePsram() > 1024 * 1024) initSdIndex();
                sdRootPending = true;
                sdEvent("SD card inserted");
                break;
        }
        return;
    }

    const bool due = static_cast<int32_t>(now - sdNextCheck) >= 0;
    if (!sdCardReady) {
        if (!due || !sdReadBudget(now)) return;
        if (cardState == CardState::Mounting && ESP.getMaxAllocHeap() < 12 * 1024) return;
        if (cardState == CardState::Mounting) submitSdJob(Job::Mount);
        else {
            if (!sdEjected && cardState != CardState::Error) cardState = CardState::Probing;
            submitSdJob(Job::Probe);
        }
        return;
    }

    static uint32_t failedTrack = 0, failedAt = 0, retryAt = 0;
    if (sdSuspect) {
        if (due && !checkSdIdentity()) removeSdMedia(false);
        return;
    }
    const bool readFault = sdPlaybackActive && !sdPaused &&
        (playbackState.sdReadMisses >= 2 || (sdAlacPlayback && playbackState.alacReadFailed));
    if (detectPin() == 0) {
        checkSdIdentity();
        return;
    }
    if (readFault) {
        if (!failedAt || failedTrack != sdPlaybackId) {
            failedTrack = sdPlaybackId;
            failedAt = retryAt = now;
            ++sdCheckFailures;
        }
        if (static_cast<int32_t>(now - retryAt) < 0) return;
        retryAt = now + 500;
        if (!checkSdIdentity()) return;
        // Let a transient read recover and keep playing all buffered audio.
        if (now - failedAt >= 2000 && !playbackState.bufferFilled) {
            stopPlayerAudio();
            finishSdPlayback("SD read failed");
            sdEvent("SD read failed");
        }
        return;
    }
    failedAt = 0;
    // No periodic bus traffic while streaming SD audio. During a transfer
    // the write path validates the card before each operation.
    if (!due || (sdPlaybackActive && !sdPaused && playbackState.running) ||
        (sdUpload.id && now - sdUpload.updatedAt < 2000) || !sdReadBudget(now)) return;
    sdNextCheck = now + period;
    checkSdIdentity();
}

uint32_t readSdWaveOrOggRate(const char* path) {
    File file = SD.open(path, FILE_READ);
    uint8_t header[27];
    if (!file || !readSdBytes(file, 0, header, sizeof(header))) return 0;

    if (memcmp(header, "OggS", 4) == 0 && header[26]) {
        uint8_t packet[31];
        if (!readSdBytes(file, sizeof(header) + header[26], packet, sizeof(packet))) return 0;
        if (memcmp(packet, "\x7f" "FLAC", 5) == 0 && memcmp(packet + 9, "fLaC", 4) == 0) {
            return readBigEndian32(packet + 27) >> 12;
        }
        if (memcmp(packet, "\x01" "vorbis", 7) == 0) return readLittleEndian32(packet + 12);
        // Opus decodes at 48 kHz. Its input-rate tag is informational.
        return 0;
    }

    if (memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4)) return 0;
    const size_t end = file.size();
    uint32_t pos = 12;
    // Bound SD reads while another track may be playing. The decoder also checks the rate.
    for (unsigned chunks = 0; chunks < 32 && end - pos >= 8; ++chunks) {
        uint8_t chunk[8];
        if (!readSdBytes(file, pos, chunk, sizeof(chunk))) return 0;
        pos += sizeof(chunk);
        const uint32_t length = readLittleEndian32(chunk + 4);
        const uint64_t paddedLength = uint64_t(length) + (length & 1);
        if (paddedLength > end - pos || paddedLength > UINT32_MAX - pos) return 0;
        if (memcmp(chunk, "fmt ", 4) == 0) {
            uint8_t format[8];
            return length >= sizeof(format) && readSdBytes(file, pos, format, sizeof(format))
                ? readLittleEndian32(format + 4) : 0;
        }
        pos += paddedLength;
    }
    return 0;
}

const char* playSdFile(const char* path, bool automatic) {
    if (!audioInitialized || !sdCardReady || sdSuspect || !path || !path[0]) {
        return "SD audio is unavailable";
    }

    // All entry points (including automatic advance) validate before stopSong.
    // A user can switch to SD while a radio connection is still pending.
    if ((sdPlaybackActive || radioIsPlaying()) && !sdReadBudget(millis()))
        return "Audio buffer filling, try again shortly";
    if ((!sdPlaybackActive || sdPaused || !playbackState.running) && !checkSdIdentity())
        return "SD card unavailable";
    if (playbackState.running && (ESP.getFreePsram() < 256 * 1024 ||
                                  ESP.getMaxAllocHeap() < 12 * 1024))
        return "Not enough memory to prepare the track";
    File probe = SD.open(path, FILE_READ);
    uint8_t signature[12];
    if (!probe || probe.isDirectory() || probe.read(signature, sizeof(signature)) != sizeof(signature))
        return "Missing or unreadable SD track";
    probe.close();
    String suffix(path);
    suffix.toLowerCase();
    const bool flac = suffix.endsWith(".flac");
    const SdPcmFormat flacFormat = flac ? readFlacPcmFormat(path) : SdPcmFormat{};
    const bool m4a = suffix.endsWith(".m4a");
    const bool mayBeAlac = m4a || suffix.endsWith(".alac") || suffix.endsWith(".caf");
    uint32_t sampleRate = flacFormat.sampleRate;
    if (flac && !sampleRate) return "Invalid FLAC header";
    if ((suffix.endsWith(".ogg") || suffix.endsWith(".opus")) && memcmp(signature, "OggS", 4))
        return "Invalid Ogg header";
    if (suffix.endsWith(".mp3") || suffix.endsWith(".aac")) {
        if (memcmp(signature, "ID3", 3) && memcmp(signature, "ADIF", 4) &&
            (signature[0] != 0xff || (signature[1] & 0xe0) != 0xe0))
            return "Invalid MP3 or AAC header";
    }
    if (suffix.endsWith(".wav") || suffix.endsWith(".ogg")) sampleRate = readSdWaveOrOggRate(path);
    if (suffix.endsWith(".wav") && !sampleRate) return "Invalid WAV header";
    const char* error = nullptr;
    AlacHandle prepared;
    if (mayBeAlac) {
        prepared = prepareAlacSd(path, m4a, error);
        if (error == SD_RATE_ERROR) showSdNotice();
        if (error) return error;
    }
    if (sampleRate > MAX_SD_SAMPLE_RATE) {
        showSdNotice();
        return SD_RATE_ERROR;
    }

    radioPlaybackStopped = false;
    sdPlaybackActive = false;
    sdArtwork.reset();
    selectedStationIndex = -1;
    resetCodecBadge();
    streamStationName[0] = '\0';
    trackArtist[0] = '\0';
    trackAlbum[0] = '\0';
    trackTitle[0] = '\0';
    portENTER_CRITICAL(&audioInfoMux);
    pendingStationNameUpdate = false;
    pendingStreamTitleUpdate = false;
    portEXIT_CRITICAL(&audioInfoMux);
    setRadioStatus("Opening SD audio file");

    stopPlayerAudio();
    portENTER_CRITICAL(&audioInfoMux);
    pendingSdTitle[0] = '\0';
    pendingSdArtist[0] = '\0';
    pendingSdAlbum[0] = '\0';
    portEXIT_CRITICAL(&audioInfoMux);
    bool openedAlac = false;
    runPlayerCommand([&](Audio& audio) {
        audio.sdSampleRateRejected.store(false, std::memory_order_relaxed);
        audio.sdDrained = false;
        audio.sdReadMisses = 0;
        openedAlac = prepared && startAlacSd(audio, prepared, error);
        if (!openedAlac && !error) {
            audio.setOutputSampleRate(flac ? Audio::SR_ORIGIN : Audio::SR_48000,
                                      flacFormat.sampleRate);
            if (!audio.connecttoFS(SD, path)) error = "Could not open SD audio file";
        }
        // Finish SD metadata and cover reads before feeding the new track.
        if (!error) {
            startLocalMonitoring(openedAlac);
            setAudioFeeding(false);
        } else audio.stopSong();
    });
    sdAlacPlayback = openedAlac;
    if (error) {
        finishSdPlayback(error == SD_RATE_ERROR ? "Playback stopped" : error);
        if (error == SD_RATE_ERROR) showSdNotice();
        return error;
    }
    sdPcmFormat = {};
    if (sdAlacPlayback) sdPcmFormat = playbackState.alacFormat;
    else if (flac) sdPcmFormat = flacFormat;
    if (path != sdPlaybackPath) strlcpy(sdPlaybackPath, path, sizeof(sdPlaybackPath));
    const char* fileName = strrchr(path, '/');
    strlcpy(sdPlaybackName, fileName ? fileName + 1 : path,
            sizeof(sdPlaybackName));
    prepareSdArtwork(path);
    ++sdPlaybackId;
    sdPlaybackOffset = 0;
    sdPaused = false;
    mainShowsSd = true;
    sdPlaybackActive = true;
    radioPlaybackScreenPending = false;
    setRadioStatus("Playing from SD card");
    if (!automatic || currentScreen == SCREEN_MAIN) drawMainScreen();
    else if (currentScreen == SCREEN_SD_BROWSER) drawSdBrowserScreen();

    sdPlaybackStartedAt = millis();
    runPlayerCommand([](Audio&) { setAudioFeeding(true); });
    return nullptr;
}

void stopUnavailableRadio(const char* message) {
    requestRadioStream(nullptr);
    radioStartup = {};
    radioPlaybackStopped = true;
    selectedStationIndex = -1;
    radioPlaybackScreenPending = false;
    resetCodecBadge();
    streamStationName[0] = '\0';
    trackArtist[0] = '\0';
    trackTitle[0] = '\0';
    setRadioStatus(message);
    recordSerialDiagnostic("[Radio] %s", message);
    if (currentScreen == SCREEN_MAIN) drawMainScreen();
}

void updateRadioStream(uint32_t now) {
    using Signal = RadioStartup::Signal;
    using Action = RadioStartup::Action;
    auto signal = Signal::Pending;
    const auto id = radioStartup.request;
    // Refresh at the deadline in case drawing or an SD probe delayed this loop.
    if (id && !radioStartup.established && !playbackState.radioPlaylistTrial &&
        now - radioStartup.since >= RadioStartup::interval)
        playbackState = audioPlaybackState();
    if (id && playbackState.radioRequest == id) {
        if (!playbackState.running && playbackState.radioPlaylistFailure) {
            recordM3uPlaylistPhase(playbackState.radioPlaylistFailure);
            stopUnavailableRadio(playbackState.radioPlaylistFailure);
            return;
        }
        const bool pcm = playbackState.radioPcm || radioPcmReceived();
        const auto& b = playbackState.buffers;
        if (pcm && requestedStationIndex >= 0 && size_t(requestedStationIndex) < radioStationCount &&
            (b.decoderWaits || b.criticalMs >= 2000))
            radioStations[requestedStationIndex].unstable = true;
        // A brief stream can produce samples and close between two UI polls.
        if (!playbackState.running) {
            if (pcm) radioStartup.established = true;
            signal = Signal::Failed;
        } else if (pcm) signal = Signal::Playing;
        else if (playbackState.radioPlaylistTrial) signal = Signal::Playlist;
        else signal = Signal::Buffering;
    }
    if (id && radioPlaylistDownloading(id)) signal = Signal::Playlist;

    switch (radioStartup.poll(now, wifiConnected, signal)) {
    case Action::Connect: {
        sdAlacPlayback = false;
        const auto& station = radioStations[requestedStationIndex];
        radioStartup.request = requestRadioStream(station.url, station.unstable, radioStartup.established);
        setRadioStatus("Connecting to radio");
        recordSerialDiagnostic("[Radio] Connecting to %s", station.name);
        break;
    }
    case Action::Buffered:
        selectedStationIndex = requestedStationIndex;
        setRadioStatus("Buffering stream");
        break;
    case Action::Started:
        selectedStationIndex = requestedStationIndex;
        setRadioStatus("Playing");
        if (currentScreen == SCREEN_MAIN && !volumePanelOpen) drawAudioInfo();
        break;
    case Action::RetryLater:
        requestRadioStream(nullptr);
        selectedStationIndex = -1;
        radioPlaybackScreenPending = true;
        resetCodecBadge();
        streamStationName[0] = trackArtist[0] = trackTitle[0] = '\0';
        setRadioStatus(!wifiConnected ? "Waiting for WiFi" : radioStartup.established ?
                       "Stream stopped; retrying" : "Connection failed; retrying");
        recordSerialDiagnostic("[Radio] %s", radioStatus);
        if (currentScreen == SCREEN_MAIN) drawMainScreen();
        break;
    case Action::Unavailable:
        stopUnavailableRadio("Station unavailable");
        break;
    case Action::Wait:
        break;
    }
}

void updateRadio() {
    if (getFirmwareUpdateSnapshot().state == FirmwareUpdateState::Installing) return;
    saveStationVolumesIfDue(millis());
    if (!audioInitialized) return;

    if (sdPlaybackActive && playbackState.sdSampleRateRejected) {
        stopPlayerAudio();
        finishSdPlayback("Playback stopped");
        showSdNotice();
        return;
    }
    if (sdPlaybackActive && sdSuspect) return;
    if (sdPlaybackActive && sdAlacPlayback && playbackState.alacReadFailed) {
        stopPlayerAudio();
        finishSdPlayback("ALAC packet read or decode failed");
    }
    updateAudioMetadata();
    const uint32_t now = millis();
    if (sdPlaybackActive && !playbackState.running && !playbackState.sdDrained &&
        now - sdPlaybackStartedAt >= 2000) {
        stopPlayerAudio();
        finishSdPlayback("SD playback failed");
    }
    if (!sdPlaybackActive && !radioPlaybackStopped && requestedStationIndex < radioStationCount)
        updateRadioStream(now);

    if (radioPlaybackScreenPending && radioIsPlaying()) {
        radioPlaybackScreenPending = false;
        if (currentScreen == SCREEN_MENU) {
            recordSerialDiagnostic("[Radio] Stream active; opening playback screen");
            drawMainScreen();
        }
    }

    if (now - lastAudioInfoDraw >= 1000) {
        lastAudioInfoDraw = now;
        drawAudioInfo();
    }
}

// ==========================================
// DISPLAY INITIALIZATION
// ==========================================
void initDisplay() {

#ifdef H705_USB
    if (!display.startPanel()) {
        Serial.println("[H705] Display allocation or initialization failed");
        while (true) delay(1000);
    }
#else
    display.begin();
#endif
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.fillScreen(TFT_BLACK);

    wifiTopBarSprite.setPsram(true);
    wifiTopBarSprite.setColorDepth(4);
    wifiTopBarSpriteReady =
        wifiTopBarSprite.createSprite(board::UI_WIDTH, HEADER_HEIGHT) && wifiTopBarSprite.getPalette();
    if (wifiTopBarSpriteReady) {
        for (size_t i = 0; i < sizeof(TOP_BAR_COLORS) / sizeof(TOP_BAR_COLORS[0]); ++i) {
            wifiTopBarSprite.setPaletteColor(i, TOP_BAR_COLORS[i]);
        }
    } else {
        wifiTopBarSprite.deleteSprite();
        recordSerialDiagnostic("[Display] Top-bar sprite allocation failed");
    }

    mainTextSprite.setColorDepth(1);
    mainTextSpriteReady = mainTextSprite.createSprite(
        MAIN_TEXT_WIDTH, MAIN_TEXT_HEIGHT) && mainTextSprite.getPalette();
    if (mainTextSpriteReady) {
        mainTextSprite.setBitmapColor(TFT_WHITE, TFT_BLACK);
    } else {
        mainTextSprite.deleteSprite();
        recordSerialDiagnostic("[Display] Text sprite allocation failed");
    }

}

void drawBootSplash(const char* status, bool firstFrame = false) {
#ifdef H705_USB
    display.fillScreen(TFT_BLACK);
    display.setTextDatum(middle_center);
    display.setFont(&lgfx::fonts::Font4);
    display.setTextColor(TFT_WHITE, TFT_BLACK);
    display.drawString("ESP32 Web Radio", board::WIDTH / 2, 98);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextColor(BROWSER_CORAL, TFT_BLACK);
    display.drawString(status, board::WIDTH / 2, 141);
    display.present(true);
#else
    constexpr uint16_t background = 0x2125;
    display.setTextDatum(top_left);
    if (firstFrame) {
        display.fillScreen(background);
        display.fillCircle(46, 74, 13, BROWSER_CORAL);
        display.drawCircle(46, 74, 8, TFT_WHITE);
        display.fillCircle(46, 74, 3, background);
        display.setFont(&lgfx::fonts::Font4);
        display.setTextSize(1);
        display.setTextColor(TFT_WHITE, background);
        display.drawString("ESP32 Web Radio", 67, 63);
    }
    display.fillRect(16, 103, 288, 25, background);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextColor(TFT_LIGHTGREY, background);
    display.setTextDatum(top_center);
    display.drawString(status, 160, 106);
#endif
    display.setTextDatum(top_left);
}

// ==========================================
// SETUP
// ==========================================
void setup() {

    Serial.setTxBufferSize(4096);
    Serial.setTxTimeoutMs(0);
    Serial.begin(115200);
    if (loadSavedWiFiCredentials()) {
        Preferences preferences;
        constexpr uint8_t missing = UINT8_MAX;
        uint8_t outputs = missing;
        if (preferences.begin("radio-wifi", true)) {
            outputs = preferences.getUChar(DIAGNOSTICS_OUTPUTS_KEY, missing);
            preferences.end();
        }
        if (outputs == missing) {
            // Adopt the saved serial preference from pre-web-diagnostics firmware.
            outputs = 0;
            if (preferences.begin("radio-diag", true)) {
                if (preferences.getBool("serial", false)) outputs = SERIAL_DIAGNOSTICS;
                preferences.end();
            }
        }
        diagnosticsOutputs.store(outputs & SETUP_DIAGNOSTICS, std::memory_order_relaxed);
    }

    initDisplay();
    drawBootSplash("Loading stations and settings", true);
    currentScreen = SCREEN_BOOT;
    if (wifiCredentialsConfigured) drawBootSplash("Starting Wi-Fi");
    initWiFi();
    initRadioIconCache();
    loadRadioStations();
    indexStationIcons();
    initTouch();
    loadTimeSettings();
    preloadTimeSettings();
    esp_sntp_set_time_sync_notification_cb(onNtpSync);

#ifdef H705_USB
    drawBootSplash("Preparing SD card");
    setRadioStatus(audioUnavailable, false);
    recordSerialDiagnostic("[H705] SD on SPI3, I2S disabled");
#else
    drawBootSplash("Preparing audio and SD card");
    initAudio();
#endif
    initSdCard();

    if (wifiCredentialsConfigured) {
        drawBootSplash(wifiStartFailed ? "Wi-Fi start failed, will retry" :
                       stationHasIp.load() ? "Wi-Fi connected" : "Connecting to Wi-Fi");
        setScreenMode(SCREEN_MENU);
        clampMenuScrollPosition();
        invalidateMenuTileCache();
        if (menuTileCacheReady) {
            const size_t count = min(radioStationCount, MENU_VISIBLE_STATIONS + 2);
            for (size_t i = 0; i < count; ++i) renderMenuTile(i, i);
        }
    } else {
        drawBootSplash("Preparing Wi-Fi setup");
        recordSerialDiagnostic("[WiFi] No saved network; scanning before setup");
        scanNearbyWiFiNetworks();
        startWiFiProvisioning();
    }
    startRadioWebServer();

    if (wifiCredentialsConfigured) updateWiFi();
    display.fillScreen(TFT_BLACK);
    drawClock();
    drawWifiStatus();
    display.drawFastHLine(10, HEADER_HEIGHT, board::UI_WIDTH - 20, TFT_DARKGREY);
    if (wifiCredentialsConfigured) drawMenuScreen(true);
    else drawWiFiSetupScreen();

}

// ==========================================
// MAIN LOOP
// ==========================================
namespace {
constexpr size_t diagnosticsContentWidth = 70;
    enum Row {
        Source, Station, Track, Codec, Depth, Mclk, Buffer, Position, Network, Dma,
        EspStatus, CpuLoad, AudioStatus, Ram, Psram, Flash, Filesystem, Ntp, NtpPeer, Event,
        SdState, SdCapacity, SdStats, SdEvent,
        M3uPlaylist, M3uStatus, M3uUrl1, M3uUrl2, M3uUrl3, M3uUrl4, M3uPrior1, M3uPrior2, RowCount
    };
using DiagnosticsRows = char[RowCount][diagnosticsContentWidth + 1];
struct TextDiagnostics {
    DiagnosticsRows rows;
    uint32_t lastSample;
    bool lastInstalling;
};
struct SerialBuffers {
    DiagnosticsRows previous;
    char frame[4096];
};
TextDiagnostics* textDiagnostics = nullptr;
SerialBuffers* serialBuffers = nullptr;

// Shared, rate-limited samples. JSON uses numeric values directly.
struct StorageStats {
    uint32_t sampledAt, filesystemSampledAt;
    unsigned long freeHeap, totalHeap, minHeap;
    unsigned long freePsram, totalPsram, minPsram;
    unsigned long flash, image, appPartition;
    unsigned long fsUsed, fsTotal;
    bool sampled, imageSampled, fsSampled;
};
static StorageStats storage = {};
int coreLoad[2] = {-1, -1};
int32_t rssi = 0;
void sampleResources(uint32_t now) {
    static uint32_t lastWifiSample = 0;
    static bool wasConnected = false;
    if (wifiConnected && (!wasConnected || now - lastWifiSample >= 2000)) {
        rssi = WiFi.RSSI();
        lastWifiSample = now;
    }
    wasConnected = wifiConnected;
#if CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER && !CONFIG_FREERTOS_SMP
    static int64_t cpuSampleAt = 0;
    static configRUN_TIME_COUNTER_TYPE previousIdle[2] = {};
    static unsigned cpuBusy[2] = {};
    static bool cpuSampleReady = false;
    const int64_t cpuNow = esp_timer_get_time();
    const int64_t cpuElapsed = cpuNow - cpuSampleAt;
    if (!cpuSampleAt || cpuElapsed >= 2000000) {
        // Sample only the two idle counters. No task enumeration or stack scan.
        cpuSampleReady = cpuSampleAt && cpuElapsed <= 12000000;
        for (int core = 0; core < 2; ++core) {
            const auto idle = ulTaskGetIdleRunTimeCounterForCore(core);
            const auto idleDelta = static_cast<configRUN_TIME_COUNTER_TYPE>(idle - previousIdle[core]);
            if (cpuSampleReady) {
                const auto idlePercent = (uint64_t(idleDelta) * 100 + cpuElapsed / 2) / cpuElapsed;
                cpuBusy[core] = 100 - std::min<uint64_t>(idlePercent, 100);
            }
            previousIdle[core] = idle;
        }
        cpuSampleAt = cpuNow;
    }
    for (int i = 0; i < 2; ++i) coreLoad[i] = cpuSampleReady ? int(cpuBusy[i]) : -1;
#endif
    if (!storage.sampled || now - storage.sampledAt >= 2000) {
        storage.sampledAt = now;
        storage.sampled = true;
        storage.freeHeap = ESP.getFreeHeap() / 1024UL;
        storage.totalHeap = ESP.getHeapSize() / 1024UL;
        storage.minHeap = ESP.getMinFreeHeap() / 1024UL;
        storage.freePsram = ESP.getFreePsram() / 1024UL;
        storage.totalPsram = ESP.getPsramSize() / 1024UL;
        storage.minPsram = ESP.getMinFreePsram() / 1024UL;
    }
}

// Owned by the main loop and its synchronous HTTP handlers. Never read files
// or format dashboard rows just to take a background sample.
struct HistorySample {
    BufferMetrics buffers;
    uint32_t ms, source, elapsed, bitrate, filled, capacity, incoming, consumed;
    uint32_t reads, readUs, readBytes, dma, underruns, rate, output, errors, attempts;
    uint16_t freeRam, freePsram;
    int8_t cpu0, cpu1, signal;
    uint8_t bits, flags;
    char codec[12], card[16];
};
constexpr uint32_t historyCapacity = 452; // 15 minutes plus rate baseline
HistorySample* historyBuffer = nullptr;
uint32_t historySession = 0, historyEnd = 0, historyAt = 0;

void sampleDashboardHistory(uint32_t now) {
    if (!(diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS)) return;
    if (historySession && now - historyAt < 2000) return;
    historyAt = now;
    if (!historySession) historySession = esp_random() | 1U;
    if (!historyBuffer) {
        const size_t bytes = historyCapacity * sizeof(HistorySample);
        if (ESP.getFreePsram() < bytes + 256 * 1024) return;
        historyBuffer = static_cast<HistorySample*>(ps_malloc(bytes));
        if (!historyBuffer) return;
    }
    sampleResources(now);
    const auto& a = playbackState;
    const bool sd = sdPlaybackActive, active = radioIsPlaying(), alac = sd && sdAlacPlayback;
    auto& h = historyBuffer[historyEnd++ % historyCapacity];
    h.ms = now;
    h.buffers = a.buffers;
    h.source = sd ? sdPlaybackId : selectedStationIndex >= 0 && size_t(selectedStationIndex) < radioStationCount
        ? radioStations[selectedStationIndex].id : 0;
    h.flags = sd | (active << 1) | (sdPaused << 2) | ((sd && a.sdBuffered) << 3);
    h.elapsed = sdPlaybackOffset + a.elapsed;
    h.bitrate = a.bitrate;
    h.capacity = active ? a.bufferCapacity : 0;
    h.filled = min(h.capacity, a.bufferFilled);
    h.incoming = a.incomingBytes;
    h.consumed = a.consumedBytes;
    const auto reads = alac ? alacReadStats() : AlacReadStats{a.readCount, a.readMicros, a.readBytes};
    h.reads = reads.count;
    h.readUs = reads.micros;
    h.readBytes = reads.bytes;
    h.dma = a.dmaBacklogRecoveries;
    h.underruns = a.inputUnderruns;
    h.freeRam = storage.freeHeap;
    h.freePsram = storage.freePsram;
    h.cpu0 = coreLoad[0];
    h.cpu1 = coreLoad[1];
    h.signal = wifiConnected ? rssi : 0;
    h.rate = sd && sdPcmFormat.sampleRate ? sdPcmFormat.sampleRate : a.sampleRate;
    h.bits = sd && sdPcmFormat.bitDepth ? sdPcmFormat.bitDepth : a.bitsPerSample;
    h.output = a.i2sOutputRate;
    h.errors = sdCheckFailures;
    h.attempts = sdMountAttempts;
    strlcpy(h.codec, active ? (alac ? "ALAC" : a.codec) : "", sizeof(h.codec));
    strlcpy(h.card, sdUpload.id ? "writing" : sd && !sdPaused ? "reading" : sdStateName(), sizeof(h.card));
}

// Compact wire order shared with decodeHistory in diagnostics.html.
void appendHistory(JsonDocument& d, uint32_t end, uint32_t limit) {
    const uint32_t oldest = historyEnd - min(historyEnd, historyCapacity);
    const uint32_t start = max(oldest, end - min(end, limit));
    d["session"] = historySession;
    d["start"] = start;
    d["oldest"] = oldest;
    auto rows = d["history"].to<JsonArray>();
    for (uint32_t i = start; i < end; ++i) {
        const auto& h = historyBuffer[i % historyCapacity];
        auto r = rows.add<JsonArray>();
        r.add(h.ms); r.add(h.source); r.add(h.flags); r.add(h.elapsed); r.add(h.bitrate);
        r.add(h.filled); r.add(h.capacity); r.add(h.incoming); r.add(h.consumed);
        r.add(h.reads); r.add(h.readUs); r.add(h.readBytes); r.add(h.dma); r.add(h.underruns);
        r.add(h.freeRam); r.add(h.freePsram); r.add(h.cpu0); r.add(h.cpu1); r.add(h.signal);
        r.add(h.rate); r.add(h.bits); r.add(h.output); r.add(h.errors); r.add(h.attempts);
        r.add(h.codec); r.add(h.card);
        const auto& b = h.buffers;
        r.add(b.block); r.add(b.bytesPerSec); r.add(b.pcmPercent); r.add(b.pcmMs);
        r.add(b.dmaMs); r.add(b.decoderWaits); r.add(b.longestGapMs); r.add(b.maxWakeUs);
        r.add(b.maxFeedMs); r.add(b.peakReadUs); r.add(b.criticalMs); r.add(uint8_t(b.pressure));
        r.add(b.prefill);
    }
}
void sampleDashboardResources(uint32_t now, bool installing) {
    sampleResources(now);
    static uint32_t lastStorageCheck = 0;
    if (!storage.flash || now - lastStorageCheck >= 2000) {
        lastStorageCheck = now;
        if (!storage.flash) storage.flash = ESP.getFlashChipSize() / 1024UL;
        if (!storage.appPartition) {
            const esp_partition_t* app = esp_ota_get_running_partition();
            if (app) storage.appPartition = app->size / 1024UL;
        }
        // Image verification and filesystem scans read flash. Only do them
        // while playback and firmware installation are idle.
        if (!playbackState.running && !sdPlaybackActive && !installing) {
            if (!storage.imageSampled) {
                storage.image = ESP.getSketchSize() / 1024UL;
                storage.imageSampled = true;
            }
            if (radioIconCacheReady &&
                (!storage.fsSampled || now - storage.filesystemSampledAt >= 10000)) {
                storage.fsUsed = LittleFS.usedBytes() / 1024UL;
                storage.fsTotal = LittleFS.totalBytes() / 1024UL;
                storage.fsSampled = true;
                storage.filesystemSampledAt = now;
            }
        }
    }
}

const DiagnosticsRows* collectDiagnosticsRows(uint32_t now, bool installing) {
    constexpr size_t contentWidth = diagnosticsContentWidth;
    if (!textDiagnostics) {
        textDiagnostics = static_cast<TextDiagnostics*>(ps_calloc(1, sizeof(TextDiagnostics)));
        if (!textDiagnostics) return nullptr;
    }
    auto& [rows, lastSample, lastInstalling] = *textDiagnostics;
    if (lastSample && now - lastSample < 250 && installing == lastInstalling) return &rows;
    lastSample = now;
    lastInstalling = installing;
    sampleDashboardResources(now, installing);
    auto row = [&]<typename... Args>(Row index, const char* format, Args... args) {
        if constexpr (sizeof...(args) == 0) {
            snprintf(rows[index], sizeof(rows[index]), "%s", format);
        } else {
            snprintf(rows[index], sizeof(rows[index]), format, args...);
        }
        // Fit the terminal's fixed grid and keep metadata from sending ANSI
        // commands. Each non-ASCII character takes one placeholder cell.
        char* output = rows[index];
        for (const unsigned char* input =
                 reinterpret_cast<const unsigned char*>(rows[index]); *input; ++input) {
            if ((*input & 0xc0) == 0x80) continue;
            *output++ = *input >= ' ' && *input <= '~' ? char(*input) : '?';
        }
        memset(output, ' ', rows[index] + contentWidth - output);
        rows[index][contentWidth] = '\0';
    };
    auto timeText = [](char (&out)[16], uint32_t seconds) {
        snprintf(out, sizeof(out), "%02lu:%02lu:%02lu",
                 static_cast<unsigned long>(seconds / 3600),
                 static_cast<unsigned long>(seconds / 60 % 60),
                 static_cast<unsigned long>(seconds % 60));
    };

    const auto& audio = playbackState;
    const bool playing = radioIsPlaying();
    row(Source, "Source       %-24s Playback    %s",
        sdPlaybackActive ? "SD card" : "Web radio",
        sdPaused ? "Paused" : playing ? "Playing" : radioStatus);
    row(Station, "%-12s %-24.24s%s", sdPlaybackActive ? "File" : "Station",
        sdPlaybackActive ? sdPlaybackName : mainStationName(),
        audio.muted ? " (muted)" : "");
    row(Track, "Track        %s%s%s", trackArtist, trackArtist[0] && trackTitle[0] ? " - " : "",
        trackTitle[0] ? trackTitle : trackArtist[0] ? "" : "--");
    char codec[25] = "--";
    if (playing) {
        snprintf(codec, sizeof(codec), "%s", sdAlacPlayback ? "ALAC" : audio.codec);
        if (audio.bitrate) {
            const auto used = strlen(codec);
            snprintf(codec + used, sizeof(codec) - used, " / %lu kbps",
                     static_cast<unsigned long>(audio.bitrate / 1000));
        }
    }
    row(Codec, "Codec        %-24s Audio out   S/PDIF optical", codec);
    const uint8_t depth = !playing ? 0 :
        sdPlaybackActive && sdPcmFormat.bitDepth ? sdPcmFormat.bitDepth : audio.bitsPerSample;
    const auto sampleRate = static_cast<unsigned long>(
        sdPlaybackActive && sdPcmFormat.sampleRate ? sdPcmFormat.sampleRate : audio.sampleRate);
    char depthText[16] = "--";
    char sampleText[16] = "--";
    if (depth) snprintf(depthText, sizeof(depthText), "%u-bit PCM", unsigned(depth));
    if (playing && sampleRate) snprintf(sampleText, sizeof(sampleText), "%lu Hz", sampleRate);
    row(Depth, "Bit depth    %-24s Sample rate %s", depthText, sampleText);

    if (board::PIN_MCLK < 0) {
        row(Mclk, "MCLK         Disabled");
    } else if (!playing || !audio.i2sOutputRate) {
        row(Mclk, "MCLK         --");
    } else if (audio.i2sClockResult != ESP_OK || audio.i2sEnableResult != ESP_OK) {
        row(Mclk, "MCLK         I2S configuration failed");
    } else {
        constexpr unsigned ratio = 256;
        const unsigned long clockHz = audio.i2sOutputRate * ratio;
        char clock[20];
        snprintf(clock, sizeof(clock), "%lu.%06lu MHz", clockHz / 1000000, clockHz % 1000000);
        row(Mclk, "MCLK         %-24s Ratio       %u x Fs", clock, ratio);
    }

    if (playing && audio.bufferCapacity) {
        const unsigned percent = uint64_t(min(audio.bufferFilled, audio.bufferCapacity)) *
                                 100 / audio.bufferCapacity;
        row(Buffer, "Input buffer %u%% (%lu / %lu KiB)", percent,
            static_cast<unsigned long>(audio.bufferFilled / 1024),
            static_cast<unsigned long>(audio.bufferCapacity / 1024));
    } else {
        row(Buffer, "Input buffer --");
    }
    if (sdPlaybackActive) {
        char elapsed[16], duration[16];
        timeText(elapsed, sdPlaybackOffset + audio.elapsed);
        if (sdTrackDuration()) {
            timeText(duration, sdTrackDuration());
            row(Position, "Elapsed      %s / %s", elapsed, duration);
        } else {
            row(Position, "Elapsed      %s", elapsed);
        }
    } else if (playing && audio.i2sOutputRate) {
        row(Position, "I2S rate     %lu Hz", static_cast<unsigned long>(audio.i2sOutputRate));
    } else {
        row(Position, "I2S rate     --");
    }

    if (wifiAPActive) {
        const IPAddress ip = WiFi.softAPIP();
        row(Network, "Wi-Fi        %-24s Device IP   %u.%u.%u.%u", "Setup hotspot",
            unsigned(ip[0]), unsigned(ip[1]), unsigned(ip[2]), unsigned(ip[3]));
    } else if (wifiConnected) {
        const IPAddress ip = WiFi.localIP();
        char status[32];
        snprintf(status, sizeof(status), "Connected (%ld dBm)", static_cast<long>(rssi));
        row(Network, "Wi-Fi        %-24s Device IP   %u.%u.%u.%u", status,
            unsigned(ip[0]), unsigned(ip[1]), unsigned(ip[2]), unsigned(ip[3]));
    } else {
        row(Network, "Wi-Fi        %-24s Device IP   --", "Disconnected");
    }

    if (audio.dmaBacklogRecoveries) {
        char recoveredAt[16];
        timeText(recoveredAt, audio.dmaRecoveryUptimeSeconds);
        row(Dma, "DMA recovery Recovered (%lu)        Last seen   %s",
            static_cast<unsigned long>(audio.dmaBacklogRecoveries), recoveredAt);
    } else {
        row(Dma, "DMA recovery None");
    }
    char uptime[16];
    timeText(uptime, esp_timer_get_time() / 1000000);
    row(EspStatus, "ESP status   %-24s Uptime      %s",
        installing ? "Installing firmware" : wifiAPActive ? "Wi-Fi setup" : "Running", uptime);
#if CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER && !CONFIG_FREERTOS_SMP
    if (coreLoad[0] >= 0) {
        row(CpuLoad, "CPU load     Core 0 %3d%%             Core 1 %3d%%", coreLoad[0], coreLoad[1]);
    } else {
        row(CpuLoad, "CPU load     Sampling...");
    }
#else
    row(CpuLoad, "CPU load     Unavailable");
#endif
    if (!audioInitialized) {
        row(AudioStatus, "I2S status   %s", audioUnavailable);
    } else if (audio.i2sOutputRate) {
        row(AudioStatus, "I2S status   Clock %.20s / Enable %.20s",
            esp_err_to_name(audio.i2sClockResult), esp_err_to_name(audio.i2sEnableResult));
    } else {
        row(AudioStatus, "I2S status   Ready");
    }

    row(Ram, "Internal RAM %lu / %lu KiB free       Minimum %lu KiB",
        storage.freeHeap, storage.totalHeap, storage.minHeap);
    if (storage.totalPsram) {
        row(Psram, "PSRAM        %lu / %lu KiB free      Minimum %lu KiB",
            storage.freePsram, storage.totalPsram, storage.minPsram);
    } else {
        row(Psram, "PSRAM        Unavailable");
    }
    if (storage.imageSampled) {
        row(Flash, "Flash        %lu KiB total          App %lu / %lu KiB",
            storage.flash, storage.image, storage.appPartition);
    } else {
        row(Flash, "Flash        %lu KiB total          App slot %lu KiB",
            storage.flash, storage.appPartition);
    }
    if (storage.fsSampled) {
        row(Filesystem, "Filesystem   %lu / %lu KiB used%s", storage.fsUsed, storage.fsTotal,
            audio.running || sdPlaybackActive || installing ? " (cached)" : "");
    } else {
        row(Filesystem, "Filesystem   %s", radioIconCacheReady ? "Waiting for idle" : "Unavailable");
    }
    portENTER_CRITICAL(&ntpSyncMux);
    const NtpSyncRecord sync = lastNtpSync;
    portEXIT_CRITICAL(&ntpSyncMux);
    if (sync.count) {
        struct tm utc;
        char timestamp[32] = "";
        gmtime_r(&sync.time, &utc);
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S UTC", &utc);
        row(Ntp, "NTP          %s (#%lu) %.24s", timestamp,
            static_cast<unsigned long>(sync.count), sync.server);
    } else {
        row(Ntp, "NTP          %s", networkClockActive ? "Waiting for first sync" : "Waiting for Wi-Fi");
    }
    row(NtpPeer, "NTP peer IP  %s", sync.peerIp[0] ? sync.peerIp : "--");
    char event[sizeof(serialEvent)];
    portENTER_CRITICAL(&serialEventMux);
    const M3uDiagnostic m3u = m3uDiagnostic;
    memcpy(event, serialEvent, sizeof(event));
    portEXIT_CRITICAL(&serialEventMux);
    event[strcspn(event, "\r\n")] = '\0';
    row(Event, "Last event   %s", event[0] ? event : "--");
    unsigned indexed = 0;
    for (uint16_t i = 0; i < sdIndexFolderCount; ++i)
        if (sdIndexFolders.get()[i].ready) ++indexed;
    row(SdState, "SD card      %-10s SPI %lu MHz   Generation %lu", sdStateName(),
        (unsigned long)sdSpiMHz, (unsigned long)sdGeneration);
    row(SdCapacity, "SD MiB       Card %llu    Used %llu    Free %llu",
        sdCardBytes >> 20, sdUsedBytes >> 20, (sdTotalBytes - min(sdTotalBytes, sdUsedBytes)) >> 20);
    row(SdStats, "SD index     %u/%u folders    Errors %lu    Mount attempts %lu",
        indexed, unsigned(SD_INDEX_FOLDER_LIMIT), (unsigned long)sdCheckFailures,
        (unsigned long)sdMountAttempts);
    row(SdEvent, "SD event     %s", sdLastEvent);
    row(M3uPlaylist, "M3U/XSPF URL %s", m3u.playlist[0] ? m3u.playlist : "--");
    row(M3uStatus, "M3U attempt  #%lu %s", static_cast<unsigned long>(m3u.number), m3u.status);
    static_assert(M3U_URL_COLUMNS + 2 == contentWidth);
    for (size_t i = 0; i < M3U_URL_ROWS; ++i) {
        row(static_cast<Row>(M3uUrl1 + i), "  %.*s", int(M3U_URL_COLUMNS),
            m3u.url + i * M3U_URL_COLUMNS);
    }
    for (size_t i = 0; i < 2; ++i) {
        const auto& prior = m3u.earlier[i];
        if (prior.number) {
            row(static_cast<Row>(M3uPrior1 + i), "#%lu %.20s %s",
                static_cast<unsigned long>(prior.number), prior.result, prior.url);
        } else {
            row(static_cast<Row>(M3uPrior1 + i), "");
        }
    }

    return &rows;
}
}

// Allocate response data in PSRAM so a slow client cannot consume audio DMA memory.
class DashboardAllocator final : public ArduinoJson::Allocator {
public:
    void* allocate(size_t n) override { return ps_malloc(n); }
    void deallocate(void* p) override { free(p); }
    void* reallocate(void* p, size_t n) override { return ps_realloc(p, n); }
};

void releaseUnusedDiagnostics(uint8_t outputs) {
    if (!(outputs & SERIAL_DIAGNOSTICS)) {
        free(serialBuffers);
        serialBuffers = nullptr;
    }
    if (!outputs) {
        free(textDiagnostics);
        textDiagnostics = nullptr;
    }
}

void resetDashboardHistory() {
    free(historyBuffer);
    historyBuffer = nullptr;
    historySession = historyEnd = historyAt = 0;
}

void sendDashboardJson(JsonDocument& d) {
    const size_t length = measureJson(d);
    std::unique_ptr<char, decltype(&free)> body(
        length <= 8192 && !d.overflowed() ? static_cast<char*>(ps_malloc(length + 1)) : nullptr, &free);
    if (!body) {
        sendJsonError(503, "Insufficient diagnostics memory");
        return;
    }
    serializeJson(d, body.get(), length + 1);
    radioWebServer.setContentLength(length);
    radioWebServer.send(200, "application/json", "");
    radioWebServer.sendContent(body.get(), length);
}

// Two short snapshots requested by the browser. Never wait for the interval
// in the HTTP handler or keep task handles/name pointers between snapshots.
static uint32_t taskSampleStarted = 0;
// All instrumentation and both snapshot requests run on loopTask.
struct LoopTiming {
    const char* name;
    uint32_t calls, totalUs, maxUs;
    LoopTiming* next;
};
static LoopTiming* loopTimings = nullptr;

template<class Action>
static inline void profileCall(const char* name, Action action) {
    const uint32_t sample = taskSampleStarted;
    if (!sample) return action();
    // Each lambda has its own type and therefore its own persistent counter.
    static LoopTiming timing{};
    if (!timing.name) {
        timing.name = name;
        timing.next = loopTimings;
        loopTimings = &timing;
    }
    const uint32_t start = micros();
    action();
    const uint32_t elapsed = micros() - start;
    if (sample != taskSampleStarted) return; // Exclude the snapshot requests.
    ++timing.calls;
    timing.totalUs += elapsed;
    if (elapsed > timing.maxUs) timing.maxUs = elapsed;
}
static bool taskSampleIdle() {
    return !playbackState.running && !sdPlaybackActive && !sdPaused &&
        !radioStartup.request && (radioPlaybackStopped || requestedStationIndex >= radioStationCount) &&
        !sdUpload.id && getFirmwareUpdateSnapshot().state != FirmwareUpdateState::Installing &&
        (diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS);
}

void sampleIdleTasks() {
    radioWebServer.sendHeader("Cache-Control", "no-store");
    if (!(diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS))
        return sendJsonError(403, "Web diagnostics are disabled");
#if CONFIG_FREERTOS_USE_TRACE_FACILITY && CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER && !CONFIG_FREERTOS_SMP
    if (!taskSampleIdle()) return sendJsonError(409, "Stop playback and transfers before measuring");
    const uint32_t now = millis();
    const uint32_t token = strtoul(radioWebServer.arg("sample").c_str(), nullptr, 10);
    if (token && (token != taskSampleStarted || now - token > 15000))
        return sendJsonError(409, "Sample interrupted or expired. Try again.");
    if (taskSampleStarted && now - taskSampleStarted < 4500)
        return sendJsonError(409, "Measurement already in progress");
    constexpr unsigned capacity = 64;
    struct Counter { UBaseType_t id; configRUN_TIME_COUNTER_TYPE ticks; };
    static Counter baseline[capacity];
    static unsigned count;
    static int64_t startedUs;
    if (ESP.getFreePsram() < 256 * 1024)
        return sendJsonError(503, "Insufficient diagnostics memory");
    std::unique_ptr<TaskStatus_t, decltype(&free)> tasks(
        static_cast<TaskStatus_t*>(ps_calloc(capacity, sizeof(TaskStatus_t))), &free);
    if (!tasks) return sendJsonError(503, "Insufficient diagnostics memory");
    const unsigned n = uxTaskGetSystemState(tasks.get(), capacity, nullptr);
    const int64_t us = esp_timer_get_time();
    if (!n) return sendJsonError(503, "Task snapshot unavailable");
    DashboardAllocator allocator;
    JsonDocument d(&allocator);
    if (!token) {
        count = n;
        for (unsigned i = 0; i < n; ++i) {
            const auto& t = tasks.get()[i];
            baseline[i] = {t.xTaskNumber, t.ulRunTimeCounter};
        }
        startedUs = us;
        for (auto* t = loopTimings; t; t = t->next)
            t->calls = t->totalUs = t->maxUs = 0;
        taskSampleStarted = now ? now : 1;
        d["sample"] = taskSampleStarted;
    } else {
        taskSampleStarted = 0;
        d["elapsedUs"] = us - startedUs;
        auto rows = d["tasks"].to<JsonArray>();
        for (unsigned i = 0; i < n; ++i) {
            const auto& t = tasks.get()[i];
            for (unsigned j = 0; j < count; ++j) {
                if (baseline[j].id != t.xTaskNumber) continue;
                auto row = rows.add<JsonArray>();
                row.add(String(t.pcTaskName));
#if CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID
                row.add(t.xCoreID == 0 || t.xCoreID == 1 ? int(t.xCoreID) : -1);
#else
                row.add(-1);
#endif
                row.add(static_cast<configRUN_TIME_COUNTER_TYPE>(t.ulRunTimeCounter - baseline[j].ticks));
                break;
            }
        }
        d["omitted"] = count + n - 2 * rows.size();
        d["board"] = board::amoled ? "H705 AMOLED" : "T-Display S3 LCD";
        auto timings = d["loop"].to<JsonArray>();
        for (auto* t = loopTimings; t; t = t->next) {
            if (!t->calls) continue;
            auto row = timings.add<JsonArray>();
            row.add(t->name);
            row.add(t->calls);
            row.add(t->totalUs);
            row.add(t->maxUs);
        }
    }
    sendDashboardJson(d);
#else
    sendJsonError(501, "Task counters unavailable in this build");
#endif
}

void sendDashboardHistory() {
    radioWebServer.sendHeader("Cache-Control", "no-store");
    if (!(diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS)) {
        sendJsonError(403, "Web diagnostics are disabled");
        return;
    }
    if (getFirmwareUpdateSnapshot().state == FirmwareUpdateState::Installing ||
        ESP.getFreePsram() < 256 * 1024) {
        sendJsonError(503, "History deferred");
        return;
    }
    DashboardAllocator allocator;
    JsonDocument d(&allocator);
    const uint32_t before = strtoul(radioWebServer.arg("before").c_str(), nullptr, 10);
    const auto pressure = playbackState.buffers.pressure;
    const uint32_t limit = pressure >= PlaybackBuffer::Emergency ? 3 :
        pressure >= PlaybackBuffer::Critical ? 6 : deferBackgroundWork() ? 10 : 20;
    appendHistory(d, min(before, historyEnd), limit);
    sendDashboardJson(d);
}

void addMemoryDiagnostics(JsonDocument& d, uint32_t now) {
    constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    d["largestFree"] = heap_caps_get_largest_free_block(internal);
    d["dmaFree"] = heap_caps_get_free_size(internal | MALLOC_CAP_DMA);

    // Inspect only the three long-lived task handles from the HTTP loop.
    // ESP-IDF reports minimum unused stack in bytes. No scans on the audio task.
    static uint32_t sampledAt = 0, mainFree = 0, audioFree = 0, sdFree = 0;
    if (!sampledAt || now - sampledAt >= 10000) {
        mainFree = uxTaskGetStackHighWaterMark(nullptr);
        if (audioInitialized) audioFree = audioFeedStackFree();
        if (sdWorkerReady) sdFree = SdMedia::workerStackFree();
        sampledAt = now;
    }
    auto stack = d["stackFree"].to<JsonObject>();
    stack["main"] = mainFree;
    if (audioInitialized) stack["audio"] = audioFree;
    if (sdWorkerReady) stack["sd"] = sdFree;
    // The short-lived updater reports its own reading before deleting itself.
    const uint32_t updateFree = lastUpdateStackFree.load(std::memory_order_relaxed);
    if (updateFree != UINT32_MAX) stack["update"] = updateFree;
}

void sendDashboardMetrics() {
    radioWebServer.sendHeader("Cache-Control", "no-store");
    if (!(diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS)) {
        sendJsonError(403, "Web diagnostics are disabled");
        return;
    }
    if (getFirmwareUpdateSnapshot().state == FirmwareUpdateState::Installing) {
        radioWebServer.send(200, "application/json", R"({"installing":true})");
        return;
    }
    if (ESP.getFreePsram() < 256 * 1024) {
        sendJsonError(503, "Monitoring deferred to protect audio");
        return;
    }
    const uint32_t now = millis();
    sampleDashboardResources(now, false);
    const auto& a = playbackState;
    const bool active = radioIsPlaying();
    const bool sd = sdPlaybackActive;
    const bool alac = sd && sdAlacPlayback;
    DashboardAllocator allocator;
    JsonDocument d(&allocator);
    d["ms"] = now;
    d["uptime"] = esp_timer_get_time() / 1000000;
    d["version"] = FIRMWARE_VERSION;
    d["playing"] = active && !sdPaused;
    d["paused"] = sdPaused;
    d["status"] = sdPaused ? "Paused" : active ? "Playing" : radioStatus;
    d["sd"] = sd;
    d["name"] = sd ? sdPlaybackName : mainStationName();
    d["title"] = trackTitle;
    d["artist"] = trackArtist;
    d["album"] = trackAlbum;
    d["volume"] = a.volume;
    d["steps"] = a.volumeSteps;
    d["muted"] = a.muted;
    if (sd) {
        d["track"] = sdPlaybackId;
        d["elapsed"] = sdPlaybackOffset + a.elapsed;
        d["duration"] = sdTrackDuration();
        if (sdArtwork) d["cover"] = sdArtworkVersion;
    } else if (selectedStationIndex >= 0 && size_t(selectedStationIndex) < radioStationCount) {
        const auto& station = radioStations[selectedStationIndex];
        d["station"] = station.id;
        if (station.iconExtension) d["cover"] = station.iconVersion;
    }
    if (active) {
        d["codec"] = alac ? "ALAC" : a.codec;
        d["rate"] = sd && sdPcmFormat.sampleRate ? sdPcmFormat.sampleRate : a.sampleRate;
        d["bits"] = sd && sdPcmFormat.bitDepth ? sdPcmFormat.bitDepth : a.bitsPerSample;
        d["bitrate"] = a.bitrate;
        d["output"] = a.i2sOutputRate;
        d["filled"] = min(a.bufferCapacity, a.bufferFilled);
        d["capacity"] = a.bufferCapacity;
        d["tail"] = sd && a.sdBuffered;
    }
    d["i2s"] = !audioInitialized ? audioUnavailable :
        a.i2sOutputRate && (a.i2sClockResult != ESP_OK || a.i2sEnableResult != ESP_OK)
        ? "Configuration failed" : "Ready";
    d["mclk"] = board::PIN_MCLK >= 0;
    d["inBytes"] = a.incomingBytes;
    d["outBytes"] = a.consumedBytes;
    d["underruns"] = a.inputUnderruns;
    const auto& b = a.buffers;
    d["block"] = b.block;
    d["bytesPerSec"] = b.bytesPerSec;
    d["pcmPercent"] = b.pcmPercent;
    d["pcmMs"] = b.pcmMs;
    d["dmaMs"] = b.dmaMs;
    d["decoderWaits"] = b.decoderWaits;
    d["longestGapMs"] = b.longestGapMs;
    d["maxWakeUs"] = b.maxWakeUs;
    d["maxFeedMs"] = b.maxFeedMs;
    d["peakReadUs"] = b.peakReadUs;
    d["criticalMs"] = b.criticalMs;
    d["pressure"] = uint8_t(b.pressure);
    d["prefill"] = b.prefill;
    d["deferWork"] = deferBackgroundWork();
    d["dma"] = a.dmaBacklogRecoveries;
    d["dmaTime"] = a.dmaRecoveryUptimeSeconds;
    if (coreLoad[0] >= 0) {
        d["cpu0"] = coreLoad[0];
        d["cpu1"] = coreLoad[1];
    }
    d["ram"] = storage.totalHeap;
    d["free"] = storage.freeHeap;
    d["minFree"] = storage.minHeap;
    addMemoryDiagnostics(d, now);
    d["psram"] = storage.totalPsram;
    d["psFree"] = storage.freePsram;
    d["minPs"] = storage.minPsram;
    d["flash"] = storage.flash;
    d["slot"] = storage.appPartition;
    if (storage.imageSampled) d["image"] = storage.image;
    if (storage.fsSampled) {
        d["fsUsed"] = storage.fsUsed;
        d["fs"] = storage.fsTotal;
    }
    d["wifi"] = wifiAPActive ? "Setup hotspot" : wifiConnected ? "Connected" : "Disconnected";
    d["reset"] = bootReason();
    d["wifiAttempts"] = wifiAttempts;
    d["wifiDrops"] = wifiDisconnects.load();
    if (wifiLastReason.load()) d["wifiReason"] = wifiLastReason.load();
    if (wifiConnected && !wifiAPActive) {
        d["channel"] = WiFi.channel();
        d["sleepOff"] = wifiPowerSaveOff;
    }
    d["idleReleases"] = radioWebServer.idleReleases;
    d["maxHandlerMs"] = radioWebServer.maxHandlerMs;
    d["maxGapMs"] = radioWebServer.maxGapMs;
    if (wifiConnected) d["rssi"] = rssi;
    if (wifiConnected || wifiAPActive) d["ip"] = (wifiAPActive ? WiFi.softAPIP() : WiFi.localIP()).toString();
    portENTER_CRITICAL(&ntpSyncMux);
    const NtpSyncRecord sync = lastNtpSync;
    portEXIT_CRITICAL(&ntpSyncMux);
    d["ntpActive"] = networkClockActive;
    if (sync.count) {
        d["ntp"] = sync.time;
        d["peer"] = sync.peerIp;
        d["server"] = sync.server;
    }
    d["card"] = sdUpload.id ? "writing" : sd && !sdPaused ? "reading" : sdStateName();
    d["spi"] = sdSpiMHz;
    d["generation"] = sdGeneration;
    d["cardSize"] = sdCardBytes;
    d["total"] = sdTotalBytes;
    d["used"] = sdUsedBytes;
    d["limit"] = SD_INDEX_FOLDER_LIMIT;
    unsigned indexed = 0;
    for (uint16_t i = 0; i < sdIndexFolderCount; ++i)
        if (sdIndexFolders.get()[i].ready) ++indexed;
    d["folders"] = indexed;
    d["errors"] = sdCheckFailures;
    d["attempts"] = sdMountAttempts;
    d["cardEvent"] = sdLastEvent;
    if (sd) {
        const auto reads = alac ? alacReadStats() : AlacReadStats{a.readCount, a.readMicros, a.readBytes};
        d["reads"] = reads.count;
        d["readUs"] = reads.micros;
        d["readBytes"] = reads.bytes;
    }
    const uint32_t after = strtoul(radioWebServer.arg("after").c_str(), nullptr, 10);
    portENTER_CRITICAL(&serialEventMux);
    const M3uDiagnostic playlist = m3uDiagnostic;
    const uint32_t end = webSequence;
    portEXIT_CRITICAL(&serialEventMux);
    d["seq"] = end;
    JsonArray events = d["events"].to<JsonArray>();
    const unsigned available = min(end, uint32_t(WEB_EVENT_COUNT));
    for (uint32_t index = end - available; index < end; ++index) {
        if (after <= end && index < after) continue;
        portENTER_CRITICAL(&serialEventMux);
        WebEvent event = webEvents[index % WEB_EVENT_COUNT];
        portEXIT_CRITICAL(&serialEventMux);
        if (event.sequence != index + 1) continue;
        auto pair = events.add<JsonArray>();
        pair.add(event.timestamp);
        pair.add(event.text);
    }
    if (playlist.number || playlist.playlist[0]) {
        d["playlist"] = playlist.playlist;
        d["stream"] = playlist.url;
        d["attempt"] = playlist.number;
        d["result"] = playlist.status;
        auto prior = d["prior"].to<JsonArray>();
        for (const auto& entry : playlist.earlier) if (entry.number) {
            auto item = prior.add<JsonArray>();
            item.add(entry.number);
            item.add(entry.result);
            item.add(entry.url);
        }
    }
    appendHistory(d, historyEnd, 3);
    sendDashboardJson(d);
}

void sendDiagnosticsMetrics() {
    if (!(diagnosticsOutputs.load(std::memory_order_relaxed) & WEB_DIAGNOSTICS)) {
        sendJsonError(403, "Web diagnostics are disabled");
        return;
    }
    const auto* rows = collectDiagnosticsRows(
        millis(), getFirmwareUpdateSnapshot().state == FirmwareUpdateState::Installing);
    std::unique_ptr<char, decltype(&free)> payload(
        static_cast<char*>(ps_malloc(sizeof(DiagnosticsRows))), &free);
    if (!rows || !payload) {
        sendJsonError(503, "Insufficient memory for diagnostics text");
        return;
    }
    size_t used = 0;
    for (const auto& row : *rows) {
        size_t length = diagnosticsContentWidth;
        while (length && row[length - 1] == ' ') --length;
        memcpy(payload.get() + used, row, length);
        used += length;
        payload.get()[used++] = '\n';
    }
    radioWebServer.sendHeader("Cache-Control", "no-store");
    radioWebServer.setContentLength(used);
    radioWebServer.send(200, "text/plain; charset=utf-8", "");
    radioWebServer.sendContent(payload.get(), used);
}

void updateSerialDashboard(uint32_t now, bool installing = false) {
    constexpr size_t width = 74;
    constexpr char border[] = "+------------------------------------------------------------------------+";
    static_assert(sizeof(border) - 1 == width);
    constexpr size_t contentWidth = diagnosticsContentWidth;
    static_assert(contentWidth == width - 4);

    static bool visible = false;
    static uint32_t lastFrame = 0;
    if (!Serial) {
        visible = false;
        lastFrame = 0;
        return;
    }

    auto send = [](const char* data, size_t size) {
        return Serial.availableForWrite() >= int(size) &&
               Serial.write(reinterpret_cast<const uint8_t*>(data), size) == size;
    };
    if (!(diagnosticsOutputs.load(std::memory_order_relaxed) & SERIAL_DIAGNOSTICS)) {
        constexpr char close[] = "\x1b[2J\x1b[H";
        if (visible && send(close, sizeof(close) - 1)) visible = false;
        if (!visible) lastFrame = 0;
        return;
    }
    if (lastFrame && now - lastFrame < 250) return;
    lastFrame = now;
    if (Serial.availableForWrite() < 128) return;

    if (!serialBuffers) {
        visible = false;
        serialBuffers = static_cast<SerialBuffers*>(ps_calloc(1, sizeof(SerialBuffers)));
        if (!serialBuffers) return;
    }
    const auto* sample = collectDiagnosticsRows(now, installing);
    if (!sample) return;
    const auto& rows = *sample;
    auto& previous = serialBuffers->previous;
    auto& frame = serialBuffers->frame;

    // Absolute cursor addresses keep every write inside the rectangle.
    // No producer other than this function writes application serial output.
    size_t length = 0;
    auto append = [&]<typename... Args>(const char* format, Args... args) {
        const size_t room = sizeof(frame) - length;
        if (!room) return;
        const int written = snprintf(frame + length, room, format, args...);
        length = written < 0 || size_t(written) >= room ? sizeof(frame) : length + written;
    };
    if (!visible) {
        char title[contentWidth + 1];
        snprintf(title, sizeof(title), "ESP32 WEB RADIO / SD PLAYER  v%s", FIRMWARE_VERSION);
        append("\x1b[2J\x1b[H%s\x1b[2;1H| %-*.*s |\x1b[3;1H%s", border,
               int(contentWidth), int(contentWidth),
               title, border);
    }
    for (int index = 0; index < RowCount; ++index) {
        if (!visible) append("\x1b[%d;1H| %s |", index + 4, rows[index]);
        else if (strcmp(previous[index], rows[index]) != 0)
            append("\x1b[%d;3H%s", index + 4, rows[index]);
    }
    if (!visible) append("\x1b[%d;1H%s", RowCount + 4, border);
    if (!length) return;
    append("\x1b[%d;1H", RowCount + 5);
    if (length >= sizeof(frame) || Serial.availableForWrite() < int(length)) return;
    visible = Serial.write(reinterpret_cast<const uint8_t*>(frame), length) == length;
    if (visible) memcpy(previous, rows, sizeof(previous));
}

#ifdef H705_USB
// Only lengthen the final yield when the H705 has no latency-sensitive work.
static uint32_t h705LoopDelayMs() {
    if (playbackState.running || sdPlaybackActive || sdPaused || radioStartup.request ||
        (!radioPlaybackStopped && requestedStationIndex < radioStationCount) ||
        radioPlaybackScreenPending || !wifiConnected || wifiDnsActive ||
        stationImportPending || radioIconUploadStarted || sdUpload.id ||
        sdJobPending || sdSuspect || sdIndexing || sdRootPending || !sdMusicSearch.empty() ||
        (currentScreen == SCREEN_SD_BROWSER && sdBrowserLoading) ||
        touchGate.down || settingsTap.down || volumeDragging || menuTouchActive ||
        menuMotionActive || menuIgnoreTouchUntilRelease) return 1;
    for (const auto& page : webPages)
        if (page.path[0] && !page.ready && !page.error) return 1;

    const uint32_t now = millis();
    if (now - lastHomeToggle < 200) return 1;
    const uint32_t elapsed = now - lastTouchCheck;
    const uint32_t interval = h705ScanInterval();
    if (elapsed >= interval) return 1;
    return std::min<uint32_t>(5, interval - elapsed);
}
#endif

#define PROFILE_CALL(expr) profileCall(#expr, [&] { expr; })
void loop() {
#ifdef H705_USB
    PROFILE_CALL(display.present());
    // The serial dashboard can be disabled on a newly provisioned device.
    static uint32_t lastUsbReport = 0;
    if (millis() - lastUsbReport >= 5000 && Serial.availableForWrite() >= 100) {
        lastUsbReport = millis();
        const IPAddress local = WiFi.localIP();
        Serial.printf("[H705 USB] touch=%d AP=%d connected=%d audio=%d SD=%s uptime=%lu ip=%u.%u.%u.%u\n",
                      touchInitialized, wifiDnsActive, wifiConnected, audioInitialized,
                      sdStateName(), static_cast<unsigned long>(lastUsbReport / 1000),
                      local[0], local[1], local[2], local[3]);
        if (Serial.availableForWrite() >= 110)
            Serial.printf("[H705 input] home=%u blocked=%u toggles=%u points=%u screen=%d scroll=%d\n",
                          touchGate.homeSamples, touchGate.blocked, touchGate.toggles,
                          touchGate.contacts, int(currentScreen), int(menuScrollPositionPx));
        if (Serial.availableForWrite() >= 84)
            Serial.printf("[H705 IRQ] edges=%u reads=%u missed=%u polling=%d\n",
                          unsigned(touchEdgeCount()),
                          unsigned(touchReads), unsigned(missedEdges), touchPollOnly);
        if (Serial.availableForWrite() >= 84)
            Serial.printf("[H705 touch] presses=%u x=%d y=%d invalid=%u down=%d\n",
                          touchGate.presses, touchGate.lastX, touchGate.lastY,
                          touchGate.invalid, touchGate.down);
    }
#endif
    // Cancel background retries without waiting for the one-second Wi-Fi poll.
    if (networkClockReset.exchange(false)) stopNetworkClock();
    uint32_t now = millis();
    if (maintenanceRestartAt) {
        if (static_cast<int32_t>(now - maintenanceRestartAt) >= 0) ESP.restart();
        delay(1);
        return;
    }
    PROFILE_CALL(playbackState = audioPlaybackState());
    static bool firmwareModalVisible = false;
    if (taskSampleStarted && (now - taskSampleStarted > 15000 || !taskSampleIdle()))
        taskSampleStarted = 0;
    static uint8_t lastFirmwareProgress = 101;
    const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
    if (update.state == FirmwareUpdateState::Installing) {
        if (!firmwareModalVisible || update.progress != lastFirmwareProgress) {
            drawFirmwareUpdateProgress(update.progress, !firmwareModalVisible,
                                       lastFirmwareProgress);
            firmwareModalVisible = true;
            lastFirmwareProgress = update.progress;
        }
        radioWebServer.service();
        updateSerialDashboard(millis(), true);
        delay(1);
        return;
    }

    if (firmwareModalVisible) {
        firmwareModalVisible = false;
        lastFirmwareProgress = 101;
        if (currentScreen == SCREEN_MAIN) drawMainScreen();
        else if (currentScreen == SCREEN_MENU) drawMenuScreen();
        else if (currentScreen == SCREEN_SD_BROWSER) drawSdBrowserScreen();
        else drawWiFiSetupScreen();
    }

    if (sdNoticeVisible && millis() - sdNoticeStartedAt >= SD_NOTICE_MS) {
        sdNoticeVisible = false;
        drawTopBar();
    }

    PROFILE_CALL(updateSdMedia(now));
    // Touch: cycle through the available screens
    PROFILE_CALL(updateTouch());
    if (maintenanceRestartAt) return;
    PROFILE_CALL(updateMenuMotion(now));

    // WiFi management
    PROFILE_CALL(updateWiFi());
    PROFILE_CALL(updateRadio());
    if (!sdSuspect) PROFILE_CALL(updateSdNavigation(now));
    PROFILE_CALL(updateStationImport());
    PROFILE_CALL(updateSdBrowser(now));
    if (sdCardReady && !sdSuspect) PROFILE_CALL(updateWebPages(now));
    PROFILE_CALL(expireSdUpload(now));
    PROFILE_CALL(updateAudioBufferBar(millis()));
    PROFILE_CALL(updateSdProgress());
    PROFILE_CALL(updateMainTextMarquees(now));
    PROFILE_CALL(updateTransportIcons());
    if (wifiDnsActive) {
        PROFILE_CALL(wifiDnsServer.processNextRequest());
    }
    PROFILE_CALL(radioWebServer.service());
    PROFILE_CALL(refreshFirmwareUpdateDisplay());
    if (deviceHostnameRestartAt &&
        static_cast<int32_t>(millis() - deviceHostnameRestartAt) >= 0) {
        recordSerialDiagnostic("[WiFi] Rebooting to apply the new hostname");
        delay(100);
        ESP.restart();
    }

    // Display the local clock; synchronization runs independently.
    if (now - lastClockDraw >= 1000) {
        lastClockDraw = now;
        PROFILE_CALL(drawClock());
        static uint32_t deferredAt = 0;
        if (!deferBackgroundWork() && (firmwareInitialCheckPending ||
             now - lastFirmwareUpdateCheck >= FIRMWARE_UPDATE_INTERVAL_MS) &&
            (!deferredAt || now - deferredAt >= 60000)) {
            bool memoryLimited = false;
            if (queueFirmwareUpdateCheck(memoryLimited)) {
                deferredAt = 0;
                recordSerialDiagnostic("[OTA] Scheduled release check");
            } else if (memoryLimited) {
                deferredAt = now;
            }
        }
    }

    PROFILE_CALL(sampleDashboardHistory(millis()));
    PROFILE_CALL(updateSerialDashboard(millis()));

#ifdef H705_USB
    delay(h705LoopDelayMs());
#else
    delay(1);
#endif
}
#undef PROFILE_CALL
