
#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <time.h>
#include <esp_sntp.h>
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
#include "codec_icons.h"
#include <TouchDrvCST.hpp>
#include <Audio.h>
#include "alac_sd.h"
#include "audio_playback.h"
#include <mbedtls/base64.h>

// ==========================================
// WIFI CONFIGURATION
// ==========================================
constexpr char DEFAULT_DEVICE_HOSTNAME[] = "esp32s3-webradio";
char deviceHostname[32] = "esp32s3-webradio";
constexpr char WIFI_SETUP_SSID[] = "ESP32-Radio-Setup";
constexpr char FIRMWARE_VERSION[] = "1.7.0";
constexpr char FIRMWARE_RELEASE_DATE[] = "2026-12-01";
constexpr char LATEST_RELEASE_API[] =
    "https://api.github.com/repos/KipiKland/esp32-web-radio-spdif/releases/latest";
constexpr char RELEASE_ASSET_PREFIX[] =
    "https://github.com/KipiKland/esp32-web-radio-spdif/releases/download/";
constexpr char RELEASE_ASSET_NAME[] = "firmware.bin";
constexpr uint32_t FIRMWARE_UPDATE_INTERVAL_MS = 60UL * 60UL * 1000UL;

enum class FirmwareUpdateState : uint8_t {
    Idle,
    Checking,
    Available,
    UpToDate,
    Installing,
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
TaskHandle_t firmwareUpdateTaskHandle = nullptr;
uint8_t firmwareUpdateOperation = 0;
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
constexpr size_t NTP_SERVER_COUNT = 3;
constexpr size_t NTP_SERVER_MAX_LENGTH = 253;
using NtpServerName = char[NTP_SERVER_MAX_LENGTH + 1];
// lwIP retains hostname pointers. Stage web edits separately from the active list.
NtpServerName ntpServerLists[2][NTP_SERVER_COUNT] = {};
NtpServerName* ntpServers = ntpServerLists[0];
const NtpServerName* activeNtpServers = nullptr;
struct NtpSyncRecord {
    uint32_t count;
    time_t time;
    char server[NTP_SERVER_MAX_LENGTH + IPADDR_STRLEN_MAX + 4];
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
    char url[256];
    uint8_t volume = DEFAULT_STATION_VOLUME;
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
WebServer radioWebServer(80);
File radioIconUploadFile;
bool radioIconUploadStarted = false;
uint32_t radioIconUploadStationId = 0;
size_t radioIconUploadBytes = 0;
bool radioIconUploadFailed = false;
String radioIconUploadError;
DNSServer wifiDnsServer;
bool wifiDnsActive = false;

struct NearbyWiFiNetwork {
    char ssid[33];
    int32_t rssi;
    bool open;
};

constexpr size_t MAX_NEARBY_WIFI_NETWORKS = 40;
NearbyWiFiNetwork nearbyWiFiNetworks[MAX_NEARBY_WIFI_NETWORKS] = {};
size_t nearbyWiFiNetworkCount = 0;
bool nearbyWiFiScanComplete = false;

// ==========================================
// HARDWARE
// ==========================================
LilyGo_T_Display_S3 display;
LGFX_Sprite mainTextSprite(&display);
LGFX_Sprite wifiTopBarSprite(&display);
TouchDrvCSTXXX touch;
bool mainTextSpriteReady = false;
bool wifiTopBarSpriteReady = false;

// Touch I2C
constexpr int TOUCH_SDA = 18;
constexpr int TOUCH_SCL = 17;
constexpr int TOUCH_IRQ = 16;
constexpr int TOUCH_RST = 21;

// WM8805 I2S
constexpr int PIN_MCLK  = 1;
constexpr int PIN_LRCK  = 2;
constexpr int PIN_BCLK  = 10;
constexpr int PIN_SDATA = 11;

// SPI micro-SD module
constexpr int PIN_SD_CS = 43;
constexpr int PIN_SD_CLK = 44;
constexpr int PIN_SD_MOSI = 12;
constexpr int PIN_SD_MISO = 13;
constexpr size_t SD_PATH_MAX = 256;

// ==========================================
// RADIO / AUDIO STATE
// ==========================================
bool audioInitialized = false;
AudioPlaybackState playbackState;
bool sdCardReady = false;
uint64_t sdCardBytes = 0;
uint64_t sdTotalBytes = 0;
uint64_t sdUsedBytes = 0;
bool sdPlaybackActive = false;
bool sdAlacPlayback = false;
uint32_t sdPlaybackStartedAt = 0;
uint32_t sdPlaybackId = 0;
uint32_t sdPlaybackOffset = 0;
uint32_t sdDmaBacklogStart = 0;
char sdPlaybackPath[SD_PATH_MAX] = "";
char sdPlaybackName[128] = "";
bool sdArtworkAvailable = false;
uint32_t sdArtworkVersion = 0;
char sdArtworkPath[32] = "";
bool stationVolumesDirty = false;
uint32_t lastStationVolumeChange = 0;
constexpr size_t NO_STATION = SIZE_MAX;
size_t requestedStationIndex = NO_STATION;
int selectedStationIndex = -1;
bool radioPlaybackStopped = false;
bool radioPlaybackScreenPending = false;
bool webPlaybackStopPending = false;
uint32_t lastRadioAttempt = 0;
uint32_t lastAudioInfoDraw = 0;
uint32_t lastAudioBufferBarUpdate = 0;
constexpr uint32_t RADIO_RETRY_MS = 15000;
constexpr uint32_t AUDIO_BUFFER_BAR_UPDATE_MS = 250;

char streamStationName[64] = "";
char trackArtist[64] = "";
char trackAlbum[96] = "";
char trackTitle[96] = "";
char radioStatus[48] = "Waiting for WiFi";
char headerClockText[24] = "NTP...";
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
    ALAC
};
CodecBadgeIcon codecBadgeIcon = CodecBadgeIcon::NONE;
struct CodecIconAsset {
    const char* name;
    const uint8_t* png;
    size_t pngSize;
    const lgfx::rgb565_t* lcd;
    int width;
    int height;
};
constexpr CodecIconAsset codecIcons[] = {
    {"", nullptr, 0, nullptr, 0, 0},
    {"aac", CODEC_ICON_AAC, sizeof(CODEC_ICON_AAC), CODEC_ICON_AAC_LCD,
     CODEC_ICON_AAC_WIDTH, CODEC_ICON_AAC_HEIGHT},
    {"ogg", CODEC_ICON_OGG, sizeof(CODEC_ICON_OGG), CODEC_ICON_OGG_LCD,
     CODEC_ICON_OGG_WIDTH, CODEC_ICON_OGG_HEIGHT},
    {"mp3", CODEC_ICON_MP3, sizeof(CODEC_ICON_MP3), CODEC_ICON_MP3_LCD,
     CODEC_ICON_MP3_WIDTH, CODEC_ICON_MP3_HEIGHT},
    {"flac", CODEC_ICON_FLAC, sizeof(CODEC_ICON_FLAC), CODEC_ICON_FLAC_LCD,
     CODEC_ICON_FLAC_WIDTH, CODEC_ICON_FLAC_HEIGHT},
    {"alac", CODEC_ICON_ALAC, sizeof(CODEC_ICON_ALAC), CODEC_ICON_ALAC_LCD,
     CODEC_ICON_ALAC_WIDTH, CODEC_ICON_ALAC_HEIGHT},
};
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
bool wifiResetConfirmationVisible = false;
bool wifiResetFailed = false;
bool firmwareInstallConfirmationVisible = false;
char configuredWiFiSSID[33] = "";
char configuredWiFiPassword[65] = "";
char pendingWiFiSSID[33] = "";
char pendingWiFiPassword[65] = "";

// Ecran courant
enum ScreenMode {
    SCREEN_MAIN,
    SCREEN_MENU,
    SCREEN_SD_BROWSER,
    SCREEN_WIFI_SETUP
};

ScreenMode currentScreen = SCREEN_MAIN;

volatile uint8_t wifiLastReason = 0;
volatile uint8_t wifiEventState = 0;

uint32_t lastWifiCheck = 0;
uint32_t lastWifiAttempt = 0;
uint32_t lastWifiDraw = 0;
uint32_t lastClockDraw = 0;
uint32_t lastLog = 0;
std::atomic<bool> serialDiagnosticsEnabled{false};
constexpr char DIAGNOSTICS_NAMESPACE[] = "radio-diag";
constexpr char DIAGNOSTICS_KEY[] = "serial";

#define DIAGNOSTICS_LOG(call) do { if (serialDiagnosticsEnabled.load()) { call; } } while (false)
uint32_t lastTouchCheck = 0;

constexpr uint32_t WIFI_RETRY_MS = 15000;
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000;
constexpr size_t MENU_VISIBLE_STATIONS = 3;
constexpr int MENU_CARD_X = 16;
constexpr int MENU_CARD_STRIDE = 96;
constexpr int MENU_CARD_Y = 55;
constexpr int MENU_CARD_SIZE = 82;
constexpr int WIFI_RESET_BUTTON_X = 12;
constexpr int FIRMWARE_UPDATE_BUTTON_X = 164;
constexpr int WIFI_SETUP_BUTTON_Y = 59;
constexpr int SETTINGS_BUTTON_WIDTH = 144;
constexpr int SETTINGS_BUTTON_HEIGHT = 69;
constexpr uint16_t BROWSER_BACKGROUND = 0x2945;
constexpr uint16_t BROWSER_PANEL = 0x18E3;
constexpr uint16_t BROWSER_BORDER = 0x39E8;
constexpr uint16_t BROWSER_CORAL = 0xFC92;
constexpr int WIFI_RESET_DIALOG_X = 28;
constexpr int WIFI_RESET_DIALOG_Y = 45;
constexpr int WIFI_RESET_DIALOG_WIDTH = 264;
constexpr int WIFI_RESET_DIALOG_HEIGHT = 112;
constexpr int MENU_TILE_HEIGHT = 170 - MENU_CARD_Y;
constexpr size_t MENU_TILE_CACHE_SIZE = MENU_VISIBLE_STATIONS + 3;
constexpr uint32_t MENU_MOTION_FRAME_MS = 25;
constexpr int RADIO_ICON_SIZE = 64;
constexpr int MAIN_ICON_Y = 31;
constexpr int MAIN_ICON_SIZE = 139;
constexpr int MAIN_ICON_X = 320 - MAIN_ICON_SIZE;
constexpr int VOLUME_BUTTON_WIDTH = 42;
constexpr int VOLUME_BUTTON_HEIGHT = 36;
constexpr int VOLUME_BUTTON_X = MAIN_ICON_X - VOLUME_BUTTON_WIDTH;
constexpr int VOLUME_BUTTON_Y = MAIN_ICON_Y + MAIN_ICON_SIZE - VOLUME_BUTTON_HEIGHT;
constexpr int VOLUME_TRACK_LEFT = MAIN_ICON_X + 14;
constexpr int VOLUME_TRACK_RIGHT = MAIN_ICON_X + MAIN_ICON_SIZE - 15;
constexpr int VOLUME_TRACK_Y = MAIN_ICON_Y + 72;
bool volumePanelOpen = false;
bool volumeDragging = false;
constexpr int AUDIO_BUFFER_BAR_X = 100;
constexpr int AUDIO_BUFFER_BAR_Y = 129;
constexpr int AUDIO_BUFFER_BAR_WIDTH = 52;
constexpr int AUDIO_BUFFER_BAR_HEIGHT = 4;
constexpr uint16_t AUDIO_BUFFER_BAR_TRACK_COLOR = 0x422A;
constexpr uint16_t AUDIO_BUFFER_BAR_SAFE_COLOR = 0x36A4;
constexpr float AUDIO_BUFFER_BAR_FULL_SCALE_SECONDS = 10.0f;
constexpr float AUDIO_BUFFER_BAR_WARNING_SECONDS = 2.0f;
constexpr float AUDIO_BUFFER_BAR_SAFE_SECONDS = 5.0f;
constexpr int MAIN_TEXT_X = 10;
constexpr int MAIN_TEXT_WIDTH = MAIN_ICON_X - MAIN_TEXT_X;
constexpr int MAIN_TEXT_HEIGHT = 20;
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
int menuDisplayedPage = -1;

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

constexpr uint32_t TOUCH_SCAN_MS = 40;
constexpr uint32_t TOUCH_DEBOUNCE_MS = 450;

// Callback du bouton tactile Home
void onHomeButton(void* userData) {
    (void)userData;
    homePending = true;
}

void getScreenTouchPosition(const TouchPoints& points,
                            uint16_t& screenX,
                            uint16_t& screenY) {
    const TouchPoint& point = points.getPoint(0);
    const uint16_t screenHeight =
        static_cast<uint16_t>(display.height());
    screenX = point.y;
    screenY = point.x < screenHeight
        ? screenHeight - 1 - point.x
        : 0;
}

// ==========================================
// WIFI EVENTS
// ==========================================
void onWifiEvent(WiFiEvent_t event,
                 WiFiEventInfo_t info) {

    switch (event) {

        case ARDUINO_EVENT_WIFI_STA_START:
            wifiEventState = 1;
            DIAGNOSTICS_LOG(Serial.println("[WiFi] Radio started"));
            break;

        case ARDUINO_EVENT_WIFI_STA_CONNECTED:
            wifiEventState = 2;
            wifiLastReason = 0;
            DIAGNOSTICS_LOG(Serial.println("[WiFi] Associated"));
            break;

        case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            wifiEventState = 3;
            wifiLastReason = 0;
            DIAGNOSTICS_LOG(Serial.println("[WiFi] Got IP"));
            break;

        case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
            wifiEventState = 4;
            wifiLastReason =
                info.wifi_sta_disconnected.reason;

            DIAGNOSTICS_LOG(Serial.printf(
                "[WiFi] Disconnected: %u\n",
                wifiLastReason
            ));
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
enum TopBarInk : uint8_t { BarBlack, BarCyan, BarWhite, BarGreen, BarGrey };
constexpr uint16_t TOP_BAR_COLORS[] = {
    TFT_BLACK, TFT_CYAN, TFT_WHITE, TFT_GREEN, TFT_DARKGREY
};

void drawTopBar() {
    constexpr int WIFI_BARS_X = 290;
    constexpr int WIFI_BAR_WIDTH = 4;
    constexpr int WIFI_BAR_STRIDE = 6;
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
        display.fillRect(0, 0, 320, 30, TFT_BLACK);
    }

    LovyanGFX* canvas = frame
        ? static_cast<LovyanGFX*>(frame)
        : &display;
    canvas->setFont(&lgfx::fonts::Font2);
    canvas->setTextSize(1);
    canvas->setTextColor(ink(BarCyan), ink(BarBlack));
    canvas->drawString(headerClockText, 10, 8);

    const bool connected = WiFi.status() == WL_CONNECTED;
    int level = 0;
    if (connected) {
        const int rssi = WiFi.RSSI();
        char signalStrength[16];
        snprintf(signalStrength, sizeof(signalStrength), "%d dBm", rssi);
        const IPAddress ip = WiFi.localIP();
        char address[16];
        snprintf(address, sizeof(address), "%u.%u.%u.%u",
                 ip[0], ip[1], ip[2], ip[3]);

        const int addressX = 22 + canvas->textWidth(headerClockText);
        const int signalX =
            WIFI_BARS_X - canvas->textWidth(signalStrength) - 8;
        const int addressWidth = signalX - addressX - 8;
        if (addressWidth > 0) {
            canvas->setTextColor(ink(BarWhite), ink(BarBlack));
            canvas->setClipRect(addressX, 0, addressWidth, 30);
            canvas->drawString(address, addressX, 8);
            canvas->clearClipRect();
        }
        canvas->setTextColor(ink(BarGreen), ink(BarBlack));
        canvas->drawString(signalStrength, signalX, 8);
        level = getWifiLevel(rssi);
    }

    for (int i = 0; i < 5; ++i) {
        const int x = WIFI_BARS_X + i * WIFI_BAR_STRIDE;
        const int height = WIFI_BAR_HEIGHTS[i];
        const uint16_t color = ink(i < level ? BarGreen : BarGrey);
        canvas->fillRect(
            x, 26 - height, WIFI_BAR_WIDTH, height, color);
    }

    if (frame) {
        frame->pushSprite(&display, 0, 0);
    }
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

    if (!readLocalClock(timeInfo)) {
        snprintf(currentDisplay,
                 sizeof(currentDisplay),
                 "NTP...");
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

    if (currentScreen != SCREEN_MAIN) return;

    constexpr int statusWidth = VOLUME_BUTTON_X - 10;
    display.fillRect(10, 145, statusWidth, 20, TFT_BLACK);
    display.setTextColor(color, TFT_BLACK);
    display.setClipRect(10, 145, statusWidth, 20);
    display.drawString(message, 10, 146);
    display.clearClipRect();
}

void drawMainScreen();
void drawWiFiSetupScreen();
bool radioIsPlaying();
void selectRadio(size_t stationIndex);
bool playSdFile(const char* path);
bool prepareSdArtwork(const char* path);
void initSdCard();
void getStationInitials(const char* name, char initials[3]);
void drawStationArtwork(uint32_t stationId, int x, int y, int size);
void drawSdArtwork(LovyanGFX& target, int x, int y, int size);
void drawStationArtwork(LovyanGFX& target, uint32_t stationId,
                        int x, int y, int size);
void resetCodecBadge();
void drawMenuScreen();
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
    runPlayerCommand([](Audio& audio) { audio.stopSong(); });
}

void setRadioStatus(const char* message, bool redraw = true) {
    snprintf(radioStatus, sizeof(radioStatus), "%s", message);

    if (redraw && currentScreen == SCREEN_MAIN) {
        showStatus(radioStatus, TFT_YELLOW);
    }
}

void finishSdPlayback(const char* status, bool redraw = true) {
    sdPlaybackActive = false;
    sdAlacPlayback = false;
    radioPlaybackStopped = true;
    trackTitle[0] = '\0';
    trackArtist[0] = '\0';
    trackAlbum[0] = '\0';
    resetCodecBadge();
    setRadioStatus(status, false);
    if (redraw && currentScreen == SCREEN_MAIN) drawMenuScreen();
    else if (redraw && currentScreen == SCREEN_SD_BROWSER) drawSdBrowserScreen();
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
        if (pendingSdTitle[0]) strlcpy(trackTitle, pendingSdTitle, sizeof(trackTitle));
        if (pendingSdArtist[0]) strlcpy(trackArtist, pendingSdArtist, sizeof(trackArtist));
        if (pendingSdAlbum[0]) strlcpy(trackAlbum, pendingSdAlbum, sizeof(trackAlbum));
    }
    pendingSdTitle[0] = '\0';
    pendingSdArtist[0] = '\0';
    pendingSdAlbum[0] = '\0';
    portEXIT_CRITICAL(&audioInfoMux);

    if (sdPlaybackActive) return;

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
    if (currentScreen != SCREEN_MAIN) return;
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

    const uint32_t reportedBitrate = playbackState.bitrate;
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
        (static_cast<float>(filled) * 8.0f) /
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

void drawAudioInfo() {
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
                color = TFT_CYAN;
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

    if (currentScreen != SCREEN_MAIN || !codecBadgeDirty) return;

    if (codecBadgeIcon != CodecBadgeIcon::NONE) {
        display.fillRect(10, 103, 162, 36, TFT_BLACK);
        const auto& icon = codecIcons[static_cast<size_t>(codecBadgeIcon)];
        display.pushImage(10, 104 + (34 - icon.height) / 2,
                          icon.width, icon.height, icon.lcd);
        display.setTextColor(TFT_WHITE, TFT_BLACK);
        if (sdPlaybackActive &&
            (codecBadgeIcon == CodecBadgeIcon::FLAC || codecBadgeIcon == CodecBadgeIcon::ALAC)) {
            char sampleRate[16];
            char bitDepth[10];
            if (sdPcmFormat.sampleRate && sdPcmFormat.bitDepth) {
                snprintf(sampleRate, sizeof(sampleRate), "%g kHz", sdPcmFormat.sampleRate / 1000.0);
                snprintf(bitDepth, sizeof(bitDepth), "%u-bit", unsigned(sdPcmFormat.bitDepth));
            } else {
                snprintf(sampleRate, sizeof(sampleRate), "-- kHz");
                snprintf(bitDepth, sizeof(bitDepth), "-- bit");
            }
            display.setFont(&lgfx::fonts::Font0);
            display.drawString(sampleRate, 100, 106);
            display.drawString(bitDepth, 100, 117);
            display.setFont(&lgfx::fonts::Font2);
        } else {
            display.drawString(codecBadgeText, 100, 113);
        }
    } else {
        display.fillRect(10, 106, 100, 28, TFT_BLACK);
        display.fillRoundRect(10, 110, 78, 20, 4, codecBadgeColor);
        display.setTextColor(TFT_WHITE, codecBadgeColor);
        display.drawString(codecBadgeText, 16, 113);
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
        display.setFont(&lgfx::fonts::Font2);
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

    LGFX_Sprite* target = mainTextSpriteReady ? &mainTextSprite : nullptr;
    if (target) {
        target->fillSprite(0);
        target->setFont(&lgfx::fonts::Font2);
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
    return wifiConnected &&
           selectedStationIndex >= 0 &&
           static_cast<size_t>(selectedStationIndex) < radioStationCount;
}

const char* mainStationName() {
    if (sdPlaybackActive) return trackTitle[0] ? trackTitle : sdPlaybackName;
    if (streamStationName[0]) return streamStationName;
    if (requestedStationIndex < radioStationCount) {
        return radioStations[requestedStationIndex].name;
    }
    return radioStationCount ? "No station selected" : "No radio configured";
}

void formatTrackCredit(char (&credit)[sizeof(artistMarquee.text)]) {
    const char* artist = trackArtist[0] || sdPlaybackActive ? trackArtist : "Unknown";
    const char* album = sdPlaybackActive ? trackAlbum : "";
    snprintf(credit, sizeof(credit), "%s%s%s", artist, *artist && *album ? " - " : "", album);
}

void updateMainTextMarquees(uint32_t now) {
    if (currentScreen != SCREEN_MAIN) return;

    const char* stationName = mainStationName();
    char artist[sizeof(artistMarquee.text)];
    formatTrackCredit(artist);
    const char* title = sdPlaybackActive ? "" :
        trackTitle[0] ? trackTitle : "Waiting for track info";

    drawMarqueeLine(radioMarquee, stationName, 40, now, false);
    drawMarqueeLine(artistMarquee, artist, 63, now, false);
    drawMarqueeLine(titleMarquee, title, 85, now, false);
}

// ==========================================
// MAIN SCREEN
// ==========================================
void setScreenMode(ScreenMode mode);

void drawVolumeButton() {
    constexpr int x = VOLUME_BUTTON_X + 6;
    constexpr int y = VOLUME_BUTTON_Y + 7;
    if (volumePanelOpen) {
        display.drawWideLine(x + 7, y + 6, x + 21, y + 20, 1, TFT_CYAN);
        display.drawWideLine(x + 21, y + 6, x + 7, y + 20, 1, TFT_CYAN);
    } else {
        display.fillRect(x + 1, y + 9, 13, 9, TFT_CYAN);
        display.fillTriangle(x + 5, y + 9, x + 13, y + 3, x + 13, y + 9, TFT_CYAN);
        display.fillTriangle(x + 5, y + 17, x + 13, y + 17, x + 13, y + 23, TFT_CYAN);
        display.fillArc(x + 11, y + 13, 9, 7, 320, 40, TFT_CYAN);
        display.fillArc(x + 11, y + 13, 15, 13, 320, 40, TFT_CYAN);
    }
}

void drawVolumeLevel() {
    if (currentScreen != SCREEN_MAIN || !volumePanelOpen) return;
    const int level = playbackState.volume;
    const int limit = playbackState.volumeSteps;
    const int knobX = VOLUME_TRACK_LEFT + level * (VOLUME_TRACK_RIGHT - VOLUME_TRACK_LEFT) / limit;
    char label[24];
    snprintf(label, sizeof(label), "%d / %d%s", level, limit, playbackState.muted ? " (muted)" : "");
    display.fillRect(VOLUME_TRACK_LEFT - 7, VOLUME_TRACK_Y - 30,
                     VOLUME_TRACK_RIGHT - VOLUME_TRACK_LEFT + 15, 40, BROWSER_PANEL);
    display.setTextColor(TFT_WHITE, BROWSER_PANEL);
    display.drawString(label, VOLUME_TRACK_LEFT, VOLUME_TRACK_Y - 30);
    display.fillRect(VOLUME_TRACK_LEFT, VOLUME_TRACK_Y - 2,
                     VOLUME_TRACK_RIGHT - VOLUME_TRACK_LEFT + 1, 5, TFT_DARKGREY);
    display.fillRect(VOLUME_TRACK_LEFT, VOLUME_TRACK_Y - 2,
                     knobX - VOLUME_TRACK_LEFT + 1, 5, BROWSER_CORAL);
    display.fillCircle(knobX, VOLUME_TRACK_Y, 7, TFT_WHITE);
}

void saveStationVolumesIfDue(uint32_t now);

void setPlayerVolume(uint8_t level) {
    if (level == playbackState.volume) return;
    runPlayerCommand([level](Audio& audio) { audio.setVolume(level); });
    if (!sdPlaybackActive && requestedStationIndex < radioStationCount) {
        radioStations[requestedStationIndex].volume = level;
        stationVolumesDirty = true;
        lastStationVolumeChange = millis();
    }
    drawVolumeLevel();
}

void drawMainScreen() {

    setScreenMode(SCREEN_MAIN);

    // Conserver la barre superieure
    display.fillRect(
        0, 31, 320, 139, TFT_BLACK
    );
    codecBadgeDirty = true;

    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);

    display.setTextColor(TFT_WHITE, TFT_BLACK);

    const char* stationName = mainStationName();
    char artist[sizeof(artistMarquee.text)];
    formatTrackCredit(artist);
    const char* title = sdPlaybackActive ? "" :
        trackTitle[0] ? trackTitle : "Waiting for track info";
    const uint32_t now = millis();
    drawMarqueeLine(radioMarquee, stationName, 40, now, true);
    showStatus(radioStatus,
               selectedStationIndex >= 0 ? TFT_GREEN : TFT_YELLOW);
    drawMarqueeLine(artistMarquee, artist, 63, now, true);
    drawMarqueeLine(titleMarquee, title, 85, now, true);

    display.fillRoundRect(
        MAIN_ICON_X, MAIN_ICON_Y, MAIN_ICON_SIZE, MAIN_ICON_SIZE, 8, BROWSER_PANEL);
    display.drawRoundRect(
        MAIN_ICON_X, MAIN_ICON_Y, MAIN_ICON_SIZE, MAIN_ICON_SIZE, 8,
        BROWSER_BORDER);
    if (volumePanelOpen) {
        display.setTextColor(TFT_WHITE, BROWSER_PANEL);
        display.drawString("Volume", VOLUME_TRACK_LEFT, MAIN_ICON_Y + 12);
        drawVolumeLevel();
    } else if (sdPlaybackActive) {
        char initials[3];
        getStationInitials(sdPlaybackName, initials);
        display.setTextColor(BROWSER_CORAL, BROWSER_PANEL);
        display.drawString(
            initials, MAIN_ICON_X + (MAIN_ICON_SIZE - 16) / 2,
            MAIN_ICON_Y + (MAIN_ICON_SIZE - 16) / 2);
        drawSdArtwork(
            display, MAIN_ICON_X + 5, MAIN_ICON_Y + 5, MAIN_ICON_SIZE - 10);
    } else if (radioStationCount && requestedStationIndex < radioStationCount) {
        char initials[3];
        getStationInitials(
            radioStations[requestedStationIndex].name, initials);
        display.setTextColor(BROWSER_CORAL, BROWSER_PANEL);
        display.drawString(
            initials, MAIN_ICON_X + (MAIN_ICON_SIZE - 16) / 2,
            MAIN_ICON_Y + (MAIN_ICON_SIZE - 16) / 2);
        drawStationArtwork(
            radioStations[requestedStationIndex].id,
            MAIN_ICON_X + 5, MAIN_ICON_Y + 5, MAIN_ICON_SIZE - 10);
    }

    drawVolumeButton();
    drawAudioInfo();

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
        DIAGNOSTICS_LOG(Serial.printf("[Icons] Cache ready: %lu bytes available\n",
                      static_cast<unsigned long>(
                          LittleFS.totalBytes() - LittleFS.usedBytes())));
    } else {
        DIAGNOSTICS_LOG(Serial.println("[Icons] Cache filesystem initialization failed"));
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

void loadDefaultRadioStations() {
    constexpr size_t count = sizeof(DEFAULT_RADIO_STATIONS) / sizeof(DEFAULT_RADIO_STATIONS[0]);
    StationList defaults = allocateStations(count);
    if (!defaults) {
        DIAGNOSTICS_LOG(Serial.println("[Radio] Could not allocate default station list"));
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        const auto& station = DEFAULT_RADIO_STATIONS[i];
        copyStation(defaults[i], station.id, station.name, station.url);
    }
    radioStations = std::move(defaults);
    radioStationCount = count;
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
    if (!stationVolumesDirty ||
        now - lastStationVolumeChange < STATION_VOLUME_SAVE_DELAY_MS) {
        return;
    }
    if (persistRadioStations(radioStations.get(), radioStationCount)) {
        stationVolumesDirty = false;
    } else {
        Serial.println("[Radio] Failed to save station volume settings");
        lastStationVolumeChange = now;
    }
}

bool readImageSignature(const char* path, bool& isJpeg, bool& isPng) {
    uint8_t signature[8] = {};
    File file = LittleFS.open(path, "r");
    if (!file) return false;
    const size_t length = file.read(signature, sizeof(signature));
    file.close();
    isJpeg = length >= 3 && signature[0] == 0xFF &&
        signature[1] == 0xD8 && signature[2] == 0xFF;
    isPng = length == sizeof(signature) && signature[0] == 0x89 &&
        signature[1] == 'P' && signature[2] == 'N' &&
        signature[3] == 'G' && signature[4] == 0x0D &&
        signature[5] == 0x0A && signature[6] == 0x1A &&
        signature[7] == 0x0A;
    return isJpeg || isPng;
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

bool findId3Artwork(File& file, uint32_t start, uint32_t end,
                   uint32_t& imageOffset, uint32_t& imageSize) {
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
        bool pictureFrame = false;
        if (id3v22) {
            frameSize = (static_cast<uint32_t>(frameHeader[3]) << 16) |
                        (static_cast<uint32_t>(frameHeader[4]) << 8) |
                        static_cast<uint32_t>(frameHeader[5]);
            pictureFrame = memcmp(frameHeader, "PIC", 3) == 0;
        } else {
            if (header[3] == 4) {
                if (!readSynchsafe32(frameHeader + 4, frameSize)) return false;
            } else {
                frameSize = readBigEndian32(frameHeader + 4);
            }
            pictureFrame = memcmp(frameHeader, "APIC", 4) == 0;
            if (pictureFrame && frameHeader[9] != 0) pictureFrame = false;
        }
        const uint64_t bodyOffset = static_cast<uint64_t>(position) +
                                    frameHeaderSize;
        if (frameSize == 0 || bodyOffset + frameSize > tagEnd) return false;
        if (pictureFrame &&
            findId3PictureData(file, static_cast<uint32_t>(bodyOffset), frameSize,
                               id3v22, imageOffset, imageSize)) {
            return true;
        }
        position = static_cast<uint32_t>(bodyOffset + frameSize);
    }
    return false;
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
        Serial.printf("[FLAC] %lu Hz %u-bit, %u ch, %llu PCM bytes\n",
                      static_cast<unsigned long>(sampleRate), unsigned(bitDepth), channels,
                      static_cast<unsigned long long>(samples * channels * sizeof(int32_t)));
    } else {
        Serial.printf("[FLAC] %lu Hz %u-bit, %u ch, PCM byte count unavailable\n",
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

bool saveSdArtwork(File& source, uint32_t imageOffset, uint32_t imageSize,
                   const uint8_t* image = nullptr) {
    constexpr char temporaryPath[] = "/sd_artwork.tmp";
    if (!radioIconCacheReady || imageSize == 0 ||
        imageSize > MAX_RADIO_ICON_BYTES || (!image && !source.seek(imageOffset))) {
        return false;
    }

    LittleFS.remove(temporaryPath);
    File output = LittleFS.open(temporaryPath, "w");
    if (!output) return false;
    uint8_t buffer[512];
    uint32_t remaining = imageSize;
    bool copied = true;
    while (remaining) {
        const size_t chunk = remaining < sizeof(buffer)
            ? remaining : sizeof(buffer);
        const uint8_t* data = image ? image + imageSize - remaining : buffer;
        if ((!image && source.read(buffer, chunk) != chunk) ||
            output.write(data, chunk) != chunk) {
            copied = false;
            break;
        }
        remaining -= chunk;
    }
    output.flush();
    output.close();
    if (!copied) {
        LittleFS.remove(temporaryPath);
        return false;
    }

    bool isJpeg = false;
    bool isPng = false;
    if (!readImageSignature(temporaryPath, isJpeg, isPng)) {
        LittleFS.remove(temporaryPath);
        return false;
    }
    const char* destination = isJpeg ? "/sd_artwork.jpg" : "/sd_artwork.png";
    LittleFS.remove("/sd_artwork.jpg");
    LittleFS.remove("/sd_artwork.png");
    if (!LittleFS.rename(temporaryPath, destination)) {
        LittleFS.remove(temporaryPath);
        return false;
    }

    strlcpy(sdArtworkPath, destination, sizeof(sdArtworkPath));
    sdArtworkAvailable = true;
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
                        saveSdArtwork(file, 0, decodedSize - imageStart, decoded.get() + imageStart)) {
                        return true;
                    }
                }
            }
        } else if (saveSdArtwork(file, 0, decodedSize, decoded.get())) {
            return true;
        }
    }
    return false;
}

bool findOggArtwork(File& file, uint32_t end) {
    // Vorbis and Opus put the comment packet immediately after identification.
    constexpr uint32_t maxPacket = 4 * ((MAX_RADIO_ICON_BYTES + 4096 + 2) / 3) + 32768;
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
                    if (!firstPacket) return packet && saveOggCommentArtwork(file, packet.get(), packetSize);
                    firstPacket = false;
                }
            }
            pos += length;
        }
    }
    return false;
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

void readCafTrackTags(File& file, uint32_t end) {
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
                if (strcasecmp(key, "album") == 0) strlcpy(trackAlbum, value, sizeof(trackAlbum));
                else if (strcasecmp(key, "artist") == 0 || strcasecmp(key, "author") == 0) {
                    strlcpy(trackArtist, value, sizeof(trackArtist));
                } else if (strcasecmp(key, "title") == 0) {
                    strlcpy(trackTitle, value, sizeof(trackTitle));
                }
            }
            return;
        }
        pos = limit;
    }
}

bool prepareSdArtwork(const char* path) {
    sdArtworkAvailable = false;
    sdArtworkPath[0] = '\0';
    if (radioIconCacheReady) {
        LittleFS.remove("/sd_artwork.jpg");
        LittleFS.remove("/sd_artwork.png");
        LittleFS.remove("/sd_artwork.tmp");
    }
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
        readCafTrackTags(audioFile, end);
    }
    if (!radioIconCacheReady) return false;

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
    if (found && saveSdArtwork(audioFile, imageOffset, imageSize)) return true;
    audioFile.close();

    // A same-name cover also works for containers without an embedded cover tag.
    String base(path);
    const int extension = base.lastIndexOf('.');
    if (extension <= base.lastIndexOf('/')) return false;
    base.remove(extension);
    for (const char* suffix : {".jpg", ".jpeg", ".png"}) {
        File cover = SD.open(base + suffix, FILE_READ);
        if (cover && cover.size() <= MAX_RADIO_ICON_BYTES &&
            saveSdArtwork(cover, 0, cover.size())) return true;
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
    DIAGNOSTICS_LOG(Serial.printf("[Web] Loaded %u stations from %s\n",
                  static_cast<unsigned>(radioStationCount), path));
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
    filter["assets"] = true;

    JsonDocument document;
    const DeserializationError parseError = deserializeJson(
        document, http.getStream(), DeserializationOption::Filter(filter));
    http.end();
    if (parseError) {
        snprintf(error, errorCapacity, "Could not read the GitHub release data");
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

    const char* binaryUrl = nullptr;
    for (JsonObjectConst asset : document["assets"].as<JsonArrayConst>()) {
        if (strcmp(asset["name"] | "", RELEASE_ASSET_NAME) == 0) {
            binaryUrl = asset["browser_download_url"] | "";
            break;
        }
    }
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

    snprintf(version, versionCapacity, "%s", tag);
    memcpy(releaseDate, publishedAt, 10);
    releaseDate[10] = '\0';
    snprintf(assetUrl, assetUrlCapacity, "%s", binaryUrl);
    return true;
}

bool queueFirmwareUpdateCheck() {
    struct tm timeInfo;
    if (!firmwareUpdateTaskHandle || !WiFi.isConnected() ||
        !readLocalClock(timeInfo)) {
        return false;
    }

    portENTER_CRITICAL(&firmwareUpdateMux);
    if (firmwareUpdate.state == FirmwareUpdateState::Checking ||
        firmwareUpdate.state == FirmwareUpdateState::Installing) {
        portEXIT_CRITICAL(&firmwareUpdateMux);
        return false;
    }
    firmwareUpdate.state = FirmwareUpdateState::Checking;
    firmwareUpdate.latestVersion[0] = '\0';
    firmwareUpdate.latestReleaseDate[0] = '\0';
    firmwareUpdate.progress = 0;
    snprintf(firmwareUpdate.message, sizeof(firmwareUpdate.message),
             "Checking GitHub for updates...");
    firmwareAssetUrl[0] = '\0';
    firmwareUpdateOperation = 1;
    portEXIT_CRITICAL(&firmwareUpdateMux);

    lastFirmwareUpdateCheck = millis();
    firmwareInitialCheckPending = false;
    xTaskNotifyGive(firmwareUpdateTaskHandle);
    return true;
}

bool queueFirmwareUpdateInstall() {
    if (!firmwareUpdateTaskHandle || !WiFi.isConnected()) return false;

    portENTER_CRITICAL(&firmwareUpdateMux);
    if (firmwareUpdate.state != FirmwareUpdateState::Available ||
        !firmwareAssetUrl[0]) {
        portEXIT_CRITICAL(&firmwareUpdateMux);
        return false;
    }
    firmwareUpdate.state = FirmwareUpdateState::Installing;
    firmwareUpdate.progress = 0;
    snprintf(firmwareUpdate.message, sizeof(firmwareUpdate.message),
             "Stopping playback before firmware installation...");
    firmwareUpdateOperation = 2;
    portEXIT_CRITICAL(&firmwareUpdateMux);

    radioPlaybackStopped = true;
    sdPlaybackActive = false;
    sdAlacPlayback = false;
    selectedStationIndex = -1;
    requestedStationIndex = NO_STATION;
    trackArtist[0] = '\0';
    trackAlbum[0] = '\0';
    trackTitle[0] = '\0';
    if (audioInitialized) stopPlayerAudio();
    xTaskNotifyGive(firmwareUpdateTaskHandle);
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
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed, error);
        DIAGNOSTICS_LOG(Serial.printf("[OTA] %s\n", error));
        return;
    }
    uint32_t versionParts[3];
    if (!parseFirmwareVersion(version, versionParts)) {
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed,
                                "Latest release tag is not MAJOR.MINOR.PATCH");
        return;
    }
    if (!isFirmwareVersionNewer(version, FIRMWARE_VERSION)) {
        setFirmwareUpdateResult(FirmwareUpdateState::UpToDate, version,
                                releaseDate, nullptr,
                                "Firmware is up to date");
        DIAGNOSTICS_LOG(Serial.printf("[OTA] Firmware is up to date (%s)\n",
                                      version));
        return;
    }

    setFirmwareUpdateResult(FirmwareUpdateState::Available, version,
                            releaseDate, assetUrl,
                            "A firmware update is available");
    DIAGNOSTICS_LOG(Serial.printf("[OTA] Firmware update available: %s\n",
                                  version));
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
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint8_t operation;
        portENTER_CRITICAL(&firmwareUpdateMux);
        operation = firmwareUpdateOperation;
        firmwareUpdateOperation = 0;
        portEXIT_CRITICAL(&firmwareUpdateMux);

        if (operation == 1) checkForFirmwareUpdate();
        else if (operation == 2) installFirmwareUpdate();
    }
}

void startFirmwareUpdateWorker() {
    if (xTaskCreatePinnedToCore(firmwareUpdateWorker, "firmwareUpdate",
                                12288, nullptr, 1,
                                &firmwareUpdateTaskHandle, 0) != pdPASS) {
        firmwareUpdateTaskHandle = nullptr;
        setFirmwareUpdateStatus(FirmwareUpdateState::Failed,
                                "Could not start the firmware update service");
        DIAGNOSTICS_LOG(Serial.println("[OTA] Could not start update worker"));
    }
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
    if (!queueFirmwareUpdateCheck()) {
        sendJsonError(409, "A firmware update operation is already in progress");
        return;
    }
    radioWebServer.send(202, "application/json", "{\"ok\":true}");
}

void handleFirmwareUpdateInstall() {
    if (!WiFi.isConnected()) {
        sendJsonError(409, "Connect the radio to Wi-Fi before installing updates");
        return;
    }
    if (!queueFirmwareUpdateInstall()) {
        sendJsonError(409, "No firmware update is available to install");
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
        File directory = SD.open(path, FILE_READ);
        if (!directory || !directory.isDirectory()) {
            directory.close();
            sendJsonError(404, "SD card directory not found");
            return;
        }

        constexpr size_t MAX_SD_DIRECTORY_ENTRIES = 128;
        size_t count = 0;
        while (File entry = directory.openNextFile()) {
            const bool isDirectory = entry.isDirectory();
            const size_t fileSize = isDirectory ? 0 : entry.size();
            String name = entry.name();
            entry.close();
            const int slash = name.lastIndexOf('/');
            if (slash >= 0) name = name.substring(slash + 1);
            if (name.isEmpty()) continue;
            if (isDirectory ? strcasecmp(name.c_str(), "System Volume Information") == 0
                            : !isSupportedSdAudioFile(name)) continue;

            char childPath[SD_PATH_MAX];
            const int pathLength = snprintf(
                childPath, sizeof(childPath), "%s%s%s", path,
                strcmp(path, "/") == 0 ? "" : "/", name.c_str());
            if (pathLength < 0 ||
                static_cast<size_t>(pathLength) >= sizeof(childPath)) {
                document["truncated"] = true;
                continue;
            }
            if (count >= MAX_SD_DIRECTORY_ENTRIES) {
                document["truncated"] = true;
                break;
            }

            JsonObject item = entries.add<JsonObject>();
            item["name"] = name;
            item["path"] = childPath;
            item["directory"] = isDirectory;
            item["size"] = fileSize;
            item["playable"] = !isDirectory;
            item["playing"] = sdPlaybackActive &&
                              strcmp(childPath, sdPlaybackPath) == 0;
            ++count;
        }
        directory.close();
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
    if (!sdCardReady) {
        sendJsonError(409, "The SD card is not mounted");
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
    File file = SD.open(path, FILE_READ);
    if (!file || file.isDirectory()) {
        file.close();
        sendJsonError(404, "SD card file not found");
        return;
    }
    const bool playable = file.size() > 0 && isSupportedSdAudioFile(path);
    file.close();
    if (!playable) {
        sendJsonError(415, "This file format is not supported or the file is empty");
        return;
    }
    if (!playSdFile(path)) {
        sendJsonError(422, radioStatus);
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
    if (!sdPlaybackActive || !sdArtworkAvailable || !sdArtworkPath[0]) {
        sendJsonError(404, "No SD track artwork is available");
        return;
    }
    File file = LittleFS.open(sdArtworkPath, "r");
    if (!file) {
        sdArtworkAvailable = false;
        sdArtworkPath[0] = '\0';
        sendJsonError(500, "Could not open cached SD artwork");
        return;
    }
    const char* contentType = strstr(sdArtworkPath, ".jpg")
        ? "image/jpeg" : "image/png";
    radioWebServer.sendHeader("Cache-Control", "no-store");
    sendPlaybackArtwork(file, contentType);
}

uint32_t sdTrackDuration() {
    return sdAlacPlayback ? playbackState.alacDuration : playbackState.duration;
}

bool sdTrackCanSeek() {
    return sdPlaybackActive && playbackState.running && sdTrackDuration() > 1 &&
           (sdAlacPlayback ? playbackState.alacCanSeek :
            playbackState.bitrate > 0 && playbackState.filePosition > 0);
}

void sendPlayerState() {
    JsonDocument document;
    const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
    document["stationListVersion"] = stationListVersion;
    document["stationId"] =
        !sdPlaybackActive && requestedStationIndex < radioStationCount
            ? radioStations[requestedStationIndex].id
            : 0U;
    document["stationName"] = mainStationName();
    if (!sdPlaybackActive && requestedStationIndex < radioStationCount &&
        radioStations[requestedStationIndex].iconExtension) {
        document["stationIconVersion"] = radioStations[requestedStationIndex].iconVersion;
    }
    document["artist"] = trackArtist;
    document["album"] = sdPlaybackActive ? trackAlbum : "";
    document["title"] = trackTitle;
    document["status"] = radioStatus;
    document["codec"] = codecBadgeText;
    document["codecIcon"] = codecIcons[static_cast<size_t>(codecBadgeIcon)].name;
    document["playing"] = radioIsPlaying();
    document["sdPlayback"] = sdPlaybackActive;
    if (sdPlaybackActive) {
        document["sdPlaybackPath"] = sdPlaybackPath;
        document["sdPlaybackId"] = sdPlaybackId;
        document["durationSeconds"] = sdTrackDuration();
        document["elapsedSeconds"] = sdPlaybackOffset + playbackState.elapsed;
        document["seekable"] = sdTrackCanSeek();
        document["sampleRate"] = playbackState.sampleRate;
    }
    document["sdArtworkAvailable"] =
        sdPlaybackActive && sdArtworkAvailable;
    document["sdArtworkVersion"] = sdArtworkVersion;
    document["stopped"] = radioPlaybackStopped;
    document["muted"] = playbackState.muted;
    document["volume"] = playbackState.volume;
    document["volumeMax"] = playbackState.volumeSteps;
    document["wifiConnected"] = wifiConnected;
    document["firmwareUpdateState"] =
        update.state == FirmwareUpdateState::Installing ? "installing" :
        update.state == FirmwareUpdateState::Failed ? "failed" : "idle";
    document["firmwareUpdateProgress"] = update.progress;
    document["firmwareUpdateMessage"] = update.message;
    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handleGetCodecIcon() {
    const String codec = radioWebServer.arg("codec");
    for (const auto& icon : codecIcons) {
        if (icon.png && codec == icon.name) {
            radioWebServer.sendHeader("Cache-Control", "public, max-age=86400");
            radioWebServer.send_P(200, "image/png",
                                  reinterpret_cast<const char*>(icon.png), icon.pngSize);
            return;
        }
    }
    sendJsonError(404, "Codec icon not found");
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
    if (strcmp(action, "select") == 0) {
        const uint32_t stationId = document["id"] | 0U;
        const int stationIndex = stationId ? findStationIndex(stationId) : -1;
        if (stationIndex < 0) {
            sendJsonError(404, "Radio station not found");
            return;
        }
        selectRadio(static_cast<size_t>(stationIndex));
    } else if (strcmp(action, "play") == 0) {
        const size_t stationIndex = requestedStationIndex < radioStationCount
            ? requestedStationIndex
            : 0;
        if (!radioStationCount) {
            sendJsonError(409, "No radio stations are configured");
            return;
        }
        radioPlaybackStopped = false;
        selectRadio(stationIndex);
    } else if (strcmp(action, "stop") == 0) {
        selectedStationIndex = -1;
        radioPlaybackScreenPending = false;
        lastRadioAttempt = millis();
        streamStationName[0] = '\0';
        finishSdPlayback("Playback stopped", false);
        webPlaybackStopPending = true;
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
        const bool muted = document["muted"].as<bool>();
        runPlayerCommand([muted](Audio& audio) { audio.setMute(muted); });
        drawVolumeLevel();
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

void handleSaveRadioStations() {
    if (rejectDuringFirmwareInstall()) return;
    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, radioWebServer.arg("plain"));
    JsonArrayConst array = document["stations"].as<JsonArrayConst>();
    if (error || array.isNull()) {
        sendJsonError(400, "Expected a stations array");
        return;
    }
    if (array.size() > MAX_RADIO_STATIONS) {
        sendJsonError(400, "The maximum is 64 stations");
        return;
    }

    StationList stagedRadioStations = allocateStations(array.size());
    if (array.size() && !stagedRadioStations) {
        sendJsonError(503, "Not enough memory to stage the station list");
        return;
    }
    size_t stagedCount = 0;
    uint32_t candidateNextId = nextRadioStationId;
    for (JsonObjectConst item : array) {
        const char* name = item["name"] | "";
        const char* url = item["url"] | "";
        uint32_t id = item["id"] | 0U;
        const JsonVariantConst volumeValue = item["volume"];
        if (!volumeValue.isNull() &&
            (!volumeValue.is<uint8_t>() ||
             volumeValue.as<uint8_t>() > MAX_STATION_VOLUME)) {
            sendJsonError(400, "Station volume must be an integer within the player range");
            return;
        }
        if (!name[0] || strlen(name) >= sizeof(stagedRadioStations[0].name)) {
            sendJsonError(400, "Station names must be 1-47 characters");
            return;
        }
        if (!isValidStreamUrl(url) ||
            strlen(url) >= sizeof(stagedRadioStations[0].url)) {
            sendJsonError(400, "Stream URLs must start with http:// or https:// and be under 256 characters");
            return;
        }

        const int existingIndex = findStationIndex(id);
        if (id != 0 && existingIndex < 0) {
            sendJsonError(400, "Unknown station ID; reload the page and retry");
            return;
        }
        if (id == 0) {
            do {
                id = candidateNextId++;
                if (candidateNextId == 0) candidateNextId = 1;
            } while (id == 0 ||
                     findStationIndex(id) >= 0 ||
                     stationExistsIn(stagedRadioStations.get(), stagedCount, id));
        }
        if (stationExistsIn(stagedRadioStations.get(), stagedCount, id)) {
            sendJsonError(400, "Duplicate station ID");
            return;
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
    document.clear();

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
        sendJsonError(500, "Could not save station list to flash");
        return;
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
        if (audioInitialized && selectedStationIndex >= 0) {
            stopPlayerAudio();
        }
        selectedStationIndex = -1;
        radioPlaybackScreenPending = true;
        lastRadioAttempt = 0;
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

void handleDeleteStationIcon() {
    if (rejectDuringFirmwareInstall()) return;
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
    const size_t slot = static_cast<size_t>(index) % MENU_TILE_CACHE_SIZE;
    if (currentScreen == SCREEN_MENU &&
        (!menuTileCacheReady || menuTileStationIndices[slot] == index)) {
        menuTileStationIndices[slot] = -1;
        drawMenuCarousel();
    }
    radioWebServer.send(200, "application/json", "{\"ok\":true}");
}

void setIconUploadError(const char* message) {
    radioIconUploadFailed = true;
    radioIconUploadError = message;
    if (radioIconUploadFile) radioIconUploadFile.close();
    LittleFS.remove("/radio_upload.tmp");
}

void handleRadioIconUpload() {
    HTTPUpload& upload = radioWebServer.upload();
    if (upload.status == UPLOAD_FILE_START) {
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
        if (radioIconUploadFailed) return;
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
        if (radioIconUploadFailed) return;
        if (radioIconUploadFile) radioIconUploadFile.close();

        bool isJpeg = false;
        bool isPng = false;
        if (!radioIconUploadBytes ||
            !readImageSignature("/radio_upload.tmp", isJpeg, isPng)) {
            setIconUploadError("Upload must be a JPEG or PNG image");
            return;
        }

        char newPath[32];
        makeStationIconPath(radioIconUploadStationId,
                            isJpeg ? "jpg" : "png",
                            newPath, sizeof(newPath));
        char oldPath[32];
        char backupPath[32];
        const bool hadOldIcon =
            findStationIconPath(radioIconUploadStationId,
                                oldPath, sizeof(oldPath));
        snprintf(backupPath, sizeof(backupPath), "/radio_%lu.bak",
                 static_cast<unsigned long>(radioIconUploadStationId));
        // Same-format replacements (including the optimizer) use one atomic rename.
        const bool changingFormat = hadOldIcon && strcmp(oldPath, newPath) != 0;
        if (changingFormat && !LittleFS.rename(oldPath, backupPath)) {
            setIconUploadError("Could not replace the previous icon");
            return;
        }
        if (!LittleFS.rename("/radio_upload.tmp", newPath)) {
            if (changingFormat) LittleFS.rename(backupPath, oldPath);
            setIconUploadError("Could not save uploaded icon");
            return;
        }
        if (changingFormat) LittleFS.remove(backupPath);
        auto& station = radioStations[findStationIndex(radioIconUploadStationId)];
        station.iconExtension = isJpeg ? "jpg" : "png";
        station.iconVersion = nextRadioRevision();
        stationListVersion = station.iconVersion;
        DIAGNOSTICS_LOG(Serial.printf("[Web] Saved icon for station ID %lu\n",
                      static_cast<unsigned long>(radioIconUploadStationId)));
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        setIconUploadError("Icon upload was interrupted");
    }
}

void handleRadioIconUploadComplete() {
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
        const size_t slot = index % MENU_TILE_CACHE_SIZE;
        if (currentScreen == SCREEN_MENU &&
            (!menuTileCacheReady || menuTileStationIndices[slot] == index)) {
            menuTileStationIndices[slot] = -1;
            drawMenuCarousel();
        }
    }
    radioIconUploadStarted = false;
    radioIconUploadBytes = 0;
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

void startNetworkClock() {
    // lwIP sends the requests, retries and applies replies in the background.
    const char* servers[NTP_SERVER_COUNT] = {};
    size_t count = 0;
    for (size_t i = 0; i < NTP_SERVER_COUNT; ++i) {
        if (ntpServers[i][0]) servers[count++] = ntpServers[i];
    }
    configTzTime(getConfiguredTimeZone(), servers[0], servers[1], servers[2]);
    activeNtpServers = ntpServers;
}

void loadTimeSettings() {
    snprintf(ntpServers[0], sizeof(ntpServers[0]), "%s", "pool.ntp.org");
    ntpServers[1][0] = '\0';
    ntpServers[2][0] = '\0';
    snprintf(configuredTimeZone, sizeof(configuredTimeZone), "%s", TZ_INFO);

    Preferences preferences;
    if (!preferences.begin("radio-time", true)) {
        DIAGNOSTICS_LOG(Serial.println("[NTP] Could not open time settings; using defaults"));
        return;
    }
    const String stored = preferences.getString("config", "");
    preferences.end();
    if (stored.isEmpty()) return;

    JsonDocument document;
    if (deserializeJson(document, stored)) {
        DIAGNOSTICS_LOG(Serial.println("[NTP] Saved time settings are invalid; using defaults"));
        return;
    }

    JsonArrayConst servers = document["servers"].as<JsonArrayConst>();
    const char* timeZone = document["timezone"] | "";
    if (servers.size() != NTP_SERVER_COUNT ||
        !findTimeZoneOption(timeZone)) {
        DIAGNOSTICS_LOG(Serial.println("[NTP] Saved time settings are invalid; using defaults"));
        return;
    }

    char loadedServers[NTP_SERVER_COUNT][NTP_SERVER_MAX_LENGTH + 1] = {};
    bool hasServer = false;
    for (size_t i = 0; i < NTP_SERVER_COUNT; ++i) {
        const char* server = servers[i] | "";
        if (!isValidNtpServer(server)) {
            DIAGNOSTICS_LOG(Serial.println("[NTP] Saved NTP server is invalid; using defaults"));
            return;
        }
        if (server[0]) hasServer = true;
        snprintf(loadedServers[i], sizeof(loadedServers[i]), "%s", server);
    }
    if (!hasServer) {
        DIAGNOSTICS_LOG(Serial.println("[NTP] No saved NTP servers; using defaults"));
        return;
    }

    memcpy(ntpServers, loadedServers, sizeof(loadedServers));
    snprintf(configuredTimeZone, sizeof(configuredTimeZone), "%s", timeZone);
}

void loadDeviceHostname() {
    Preferences preferences;
    if (!preferences.begin("radio-wifi", true)) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Could not open hostname storage; using default"));
        return;
    }

    const String stored =
        preferences.getString("hostname", DEFAULT_DEVICE_HOSTNAME);
    preferences.end();
    if (!isValidDeviceHostname(stored.c_str())) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Saved hostname is invalid; using default"));
        return;
    }
    snprintf(deviceHostname, sizeof(deviceHostname), "%s", stored.c_str());
}

bool storeDeviceHostname(const char* hostname) {
    Preferences preferences;
    if (!preferences.begin("radio-wifi", false)) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Could not open hostname storage"));
        return false;
    }
    const bool saved = preferences.putString("hostname", hostname) > 0;
    preferences.end();
    if (!saved) DIAGNOSTICS_LOG(Serial.println("[WiFi] Could not save hostname"));
    return saved;
}

bool loadSavedWiFiCredentials() {
    Preferences preferences;
    if (!preferences.begin("radio-wifi", true)) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Could not open credential storage"));
        return false;
    }

    const String stored = preferences.getString("credentials", "");
    preferences.end();
    if (stored.isEmpty()) return false;

    JsonDocument document;
    if (deserializeJson(document, stored)) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Saved credentials are invalid"));
        return false;
    }

    const char* ssid = document["ssid"] | "";
    const char* password = document["password"] | "";
    const size_t passwordLength = strlen(password);
    if (!ssid[0] || strlen(ssid) > 32 ||
        passwordLength > 64 || !isValidWiFiPassword(password)) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Saved credentials have invalid lengths"));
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
    const bool saved =
        preferences.putString("credentials", serialized) == serialized.length();
    preferences.end();
    return saved;
}

bool scanNearbyWiFiNetworks() {
    nearbyWiFiNetworkCount = 0;
    nearbyWiFiScanComplete = false;
    WiFi.mode(WIFI_STA);

    DIAGNOSTICS_LOG(Serial.println("[WiFi] Scanning nearby networks before setup hotspot"));
    const int16_t found = WiFi.scanNetworks(false, true);
    if (found < 0) {
        WiFi.scanDelete();
        DIAGNOSTICS_LOG(Serial.printf("[WiFi] Startup network scan failed: %d\n", found));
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
    DIAGNOSTICS_LOG(Serial.printf("[WiFi] Startup scan found %u networks\n",
                  static_cast<unsigned>(nearbyWiFiNetworkCount)));
    return true;
}

bool startWiFiProvisioning() {
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_AP);

    if (!WiFi.softAP(WIFI_SETUP_SSID)) {
        wifiAPActive = false;
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Could not start setup hotspot"));
        setRadioStatus("Wi-Fi setup hotspot failed");
        if (currentScreen == SCREEN_WIFI_SETUP) drawWiFiSetupScreen();
        return false;
    }

    wifiAPActive = true;
    wifiDnsActive = wifiDnsServer.start(53, "*", WiFi.softAPIP());
    if (wifiDnsActive) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Captive portal DNS started"));
    } else {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Could not start captive portal DNS"));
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

    DIAGNOSTICS_LOG(Serial.printf("[WiFi] Setup hotspot: %s\n", WIFI_SETUP_SSID));
    DIAGNOSTICS_LOG(Serial.printf("[WiFi] Open http://%s/ to configure Wi-Fi\n",
                  WiFi.softAPIP().toString().c_str()));
    if (currentScreen == SCREEN_WIFI_SETUP) drawWiFiSetupScreen();
    return true;
}

bool eraseSavedWiFiCredentials() {
    Preferences preferences;
    if (!preferences.begin("radio-wifi", false)) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Could not open credential storage to erase"));
        return false;
    }

    const bool removed = !preferences.isKey("credentials") ||
                         preferences.remove("credentials");
    preferences.end();
    if (!removed) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Could not erase saved credentials"));
        return false;
    }

    configuredWiFiSSID[0] = '\0';
    configuredWiFiPassword[0] = '\0';
    wifiCredentialsConfigured = false;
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
    DIAGNOSTICS_LOG(Serial.printf("[WiFi] Testing network: %s\n", ssid));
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

void sendTimeSettings() {
    JsonDocument document;
    JsonArray servers = document["servers"].to<JsonArray>();
    for (size_t i = 0; i < NTP_SERVER_COUNT; ++i) {
        servers.add(ntpServers[i]);
    }
    document["timezone"] = getConfiguredTimeZone();

    JsonArray timeZones = document["timezones"].to<JsonArray>();
    for (size_t i = 0; i < TIME_ZONE_OPTION_COUNT; ++i) {
        JsonObject option = timeZones.add<JsonObject>();
        option["label"] = TIME_ZONE_OPTIONS[i].label;
        option["value"] = TIME_ZONE_OPTIONS[i].posixRule;
    }

    String response;
    serializeJson(document, response);
    radioWebServer.send(200, "application/json", response);
}

void handleSaveTimeSettings() {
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
        sendJsonError(400, "Exactly three NTP server fields are required");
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
        sendJsonError(400, "At least one NTP server is required");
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
    DIAGNOSTICS_LOG(Serial.println("[NTP] Time settings saved; synchronization requested"));
    radioWebServer.send(200, "application/json", "{\"ok\":true}");
    if (wifiConnected) startNetworkClock();
}

void sendSerialDiagnosticsSetting() {
    radioWebServer.send(200, "application/json", serialDiagnosticsEnabled.load()
        ? "{\"enabled\":true}" : "{\"enabled\":false}");
}

void handleSaveSerialDiagnosticsSetting() {
    if (rejectDuringFirmwareInstall()) return;
    JsonDocument document;
    if (deserializeJson(document, radioWebServer.arg("plain")) ||
        !document["enabled"].is<bool>()) {
        sendJsonError(400, "Expected a boolean diagnostics setting");
        return;
    }
    const bool enabled = document["enabled"].as<bool>();
    if (enabled != serialDiagnosticsEnabled.load()) {
        Preferences preferences;
        if (!preferences.begin(DIAGNOSTICS_NAMESPACE, false) ||
            !preferences.putBool(DIAGNOSTICS_KEY, enabled)) {
            sendJsonError(500, "Could not save the serial diagnostics setting");
            return;
        }
        serialDiagnosticsEnabled.store(enabled);
    }
    sendSerialDiagnosticsSetting();
}

void startRadioWebServer() {
    const char* headers[] = {"Accept-Encoding"};
    radioWebServer.collectHeaders(headers, 1);
    radioWebServer.on("/", HTTP_GET, []() {
        const bool wifiSetup = wifiAPActive || !wifiCredentialsConfigured;
        sendRadioWebPage(radioWebServer,
                         wifiSetup ? RadioWebPage::WiFiSetup : RadioWebPage::Player);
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
    radioWebServer.on("/api/diagnostics", HTTP_GET, sendSerialDiagnosticsSetting);
    radioWebServer.on("/api/diagnostics", HTTP_POST, handleSaveSerialDiagnosticsSetting);
    radioWebServer.on("/api/time", HTTP_GET, sendTimeSettings);
    radioWebServer.on("/api/time", HTTP_POST, handleSaveTimeSettings);
    radioWebServer.on("/api/stations", HTTP_GET, sendRadioStationList);
    radioWebServer.on("/api/stations", HTTP_POST, handleSaveRadioStations);
    radioWebServer.on("/api/player", HTTP_GET, sendPlayerState);
    radioWebServer.on("/api/player", HTTP_POST, handlePlayerControl);
    radioWebServer.on("/api/sd/list", HTTP_GET, handleGetSdListing);
    radioWebServer.on("/api/sd/play", HTTP_POST, handlePlaySdFile);
    radioWebServer.on("/api/sd/artwork", HTTP_GET, handleGetSdArtwork);
    radioWebServer.on("/api/codec-icon", HTTP_GET, handleGetCodecIcon);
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
    radioWebServer.begin();
    DIAGNOSTICS_LOG(Serial.println("[Web] Radio settings server listening on port 80"));
}

void drawStationArtwork(LovyanGFX& target, uint32_t stationId,
                        int x, int y, int size) {
    if (!radioIconCacheReady) return;

    char path[32];
    if (!findStationIconPath(stationId, path, sizeof(path))) {
        return;
    }

    const bool drawn = strstr(path, ".jpg")
        ? target.drawJpgFile(
              LittleFS, path, x, y, size, size, 0, 0,
              0.0f, 0.0f, datum_t::middle_center)
        : target.drawPngFile(
              LittleFS, path, x, y, size, size, 0, 0,
              0.0f, 0.0f, datum_t::middle_center);
    if (!drawn) {
        deleteStationIcon(stationId);
        DIAGNOSTICS_LOG(Serial.printf("[Icons] Could not decode artwork for station ID %lu\n",
                      static_cast<unsigned long>(stationId)));
    }
}

void drawStationArtwork(uint32_t stationId, int x, int y, int size) {
    drawStationArtwork(display, stationId, x, y, size);
}

void drawSdArtwork(LovyanGFX& target, int x, int y, int size) {
    if (!radioIconCacheReady || !sdArtworkAvailable || !sdArtworkPath[0]) {
        return;
    }

    const bool drawn = strstr(sdArtworkPath, ".jpg")
        ? target.drawJpgFile(
              LittleFS, sdArtworkPath, x, y, size, size, 0, 0,
              0.0f, 0.0f, datum_t::middle_center)
        : target.drawPngFile(
              LittleFS, sdArtworkPath, x, y, size, size, 0, 0,
              0.0f, 0.0f, datum_t::middle_center);
    if (!drawn) {
        Serial.println("[SD] Embedded artwork could not be decoded");
        LittleFS.remove(sdArtworkPath);
        sdArtworkAvailable = false;
        sdArtworkPath[0] = '\0';
    }
}

void invalidateMenuTileCache() {
    for (size_t slot = 0; slot < MENU_TILE_CACHE_SIZE; ++slot) {
        menuTileStationIndices[slot] = -1;
    }
}

void clampMenuScrollPosition() {
    const size_t maxFirstStation =
        radioStationCount > MENU_VISIBLE_STATIONS
            ? radioStationCount - MENU_VISIBLE_STATIONS
            : 0;
    const float maxScroll =
        static_cast<float>(maxFirstStation * MENU_CARD_STRIDE);
    if (menuScrollPositionPx < 0.0f) menuScrollPositionPx = 0.0f;
    if (menuScrollPositionPx > maxScroll) menuScrollPositionPx = maxScroll;
    menuFirstStation =
        static_cast<size_t>(menuScrollPositionPx / MENU_CARD_STRIDE);
    if (menuFirstStation > maxFirstStation) {
        menuFirstStation = maxFirstStation;
    }
}

void drawMenuTileContents(LovyanGFX& target, size_t stationIndex,
                          int x, int y) {
    const bool selected = stationIndex == requestedStationIndex;
    const uint16_t background = BROWSER_PANEL;

    target.setFont(&lgfx::fonts::Font2);
    target.setTextSize(1);
    target.fillRoundRect(
        x, y, MENU_CARD_SIZE, MENU_CARD_SIZE, 8, background);
    target.drawRoundRect(
        x, y, MENU_CARD_SIZE, MENU_CARD_SIZE, 8,
        selected ? BROWSER_CORAL : BROWSER_BORDER);

    char initials[3];
    getStationInitials(radioStations[stationIndex].name, initials);
    target.setTextColor(BROWSER_CORAL, background);
    target.drawString(initials, x + 30, y + 30);

    const int iconOffset = (MENU_CARD_SIZE - RADIO_ICON_SIZE) / 2;
    drawStationArtwork(
        target, radioStations[stationIndex].id,
        x + iconOffset, y + iconOffset, RADIO_ICON_SIZE);

    const char* name = radioStations[stationIndex].name;
    char firstLine[14];
    char secondLine[14];
    snprintf(firstLine, sizeof(firstLine), "%.13s", name);
    snprintf(secondLine, sizeof(secondLine), "%s",
             strlen(name) > 13 ? name + 13 : "");
    target.setTextColor(TFT_WHITE, BROWSER_BACKGROUND);
    target.drawString(firstLine, x, y + MENU_CARD_SIZE + 3);
    if (secondLine[0]) {
        target.drawString(secondLine, x, y + MENU_CARD_SIZE + 17);
    }
}

void renderMenuTile(size_t stationIndex, size_t slot) {
    LGFX_Sprite& tile = menuTileSprites[slot];
    const bool selected = stationIndex == requestedStationIndex;
    tile.fillSprite(BROWSER_BACKGROUND);
    drawMenuTileContents(tile, stationIndex, 0, 0);

    menuTileStationIndices[slot] = static_cast<int>(stationIndex);
    menuTileStationIds[slot] = radioStations[stationIndex].id;
    menuTileSelected[slot] = selected;
}

void drawMenuPageIndicator() {
    if (menuDisplayedPage == static_cast<int>(menuFirstStation)) return;
    menuDisplayedPage = static_cast<int>(menuFirstStation);

    display.fillRect(248, 31, 72, 22, BROWSER_BACKGROUND);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.setTextColor(TFT_LIGHTGREY, BROWSER_BACKGROUND);

    char page[24];
    if (radioStationCount == 0) {
        snprintf(page, sizeof(page), "No stations");
    } else {
        const size_t lastStation =
            menuFirstStation + MENU_VISIBLE_STATIONS < radioStationCount
                ? menuFirstStation + MENU_VISIBLE_STATIONS
                : radioStationCount;
        snprintf(page, sizeof(page), "%u-%u of %u",
                 static_cast<unsigned>(menuFirstStation + 1),
                 static_cast<unsigned>(lastStation),
                 static_cast<unsigned>(radioStationCount));
    }
    display.drawString(page, 248, 35);
}

void drawMenuCarousel() {
    clampMenuScrollPosition();
    const int scrollPx = static_cast<int>(menuScrollPositionPx);
    if (!menuCarouselFrameReady) {
        display.fillRect(0, MENU_CARD_Y, 320, MENU_TILE_HEIGHT, BROWSER_BACKGROUND);
        display.setClipRect(0, MENU_CARD_Y, 320, MENU_TILE_HEIGHT);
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
        drawMenuPageIndicator();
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
                 (stationIndex == requestedStationIndex))) {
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
    drawMenuPageIndicator();
}

void initMenuCarousel() {
    menuCarouselFrame.setPsram(true);
    menuCarouselFrame.setColorDepth(16);
    menuCarouselFrameReady =
        menuCarouselFrame.createSprite(320, MENU_TILE_HEIGHT) != nullptr;
    if (!menuCarouselFrameReady) {
        DIAGNOSTICS_LOG(Serial.println("[Menu] Could not allocate carousel frame"));
        return;
    }

    menuTileCacheReady = menuCarouselFrameReady;
    for (size_t slot = 0; slot < MENU_TILE_CACHE_SIZE; ++slot) {
        menuTileSprites[slot].setPsram(true);
        menuTileSprites[slot].setColorDepth(16);
        if (!menuTileSprites[slot].createSprite(
                MENU_CARD_STRIDE, MENU_TILE_HEIGHT)) {
            menuTileCacheReady = false;
            DIAGNOSTICS_LOG(Serial.printf("[Menu] Could not allocate tile cache %u\n",
                          static_cast<unsigned>(slot)));
            for (size_t i = 0; i < slot; ++i) menuTileSprites[i].deleteSprite();
            break;
        }
    }
}

namespace {
constexpr size_t SD_CARDS_PER_PAGE = 3;
struct SdBrowserEntry {
    char path[SD_PATH_MAX];
    bool directory;
};

std::vector<File> sdMusicSearch;
bool sdMusicAvailable = false;
File sdBrowserDirectory;
char sdBrowserPath[SD_PATH_MAX] = "/";
SdBrowserEntry sdBrowserEntries[SD_CARDS_PER_PAGE];
SdBrowserEntry sdBrowserNextEntry;
size_t sdBrowserOffset = 0;
size_t sdBrowserSkipped = 0;
size_t sdBrowserCount = 0;
bool sdBrowserLoading = false;
bool sdBrowserHasNext = false;
const char* sdBrowserError = nullptr;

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
    display.fillRect(0, 31, 320, 139, BROWSER_BACKGROUND);
    display.setTextDatum(top_left);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.fillCircle(17, 42, 5, BROWSER_CORAL);
    display.setTextColor(TFT_WHITE, BROWSER_BACKGROUND);
    display.drawString(title, 29, 34);
}

void resetSdBrowserPage(size_t offset) {
    sdBrowserDirectory.close();
    sdBrowserOffset = offset;
    sdBrowserSkipped = 0;
    sdBrowserCount = 0;
    sdBrowserLoading = true;
    sdBrowserHasNext = false;
    sdBrowserError = nullptr;
}

void updateSdBrowser(uint32_t now) {
    if (!sdCardReady || !wifiCredentialsConfigured) return;
    if (sdMusicSearch.empty() &&
        (currentScreen != SCREEN_SD_BROWSER || !sdBrowserLoading)) return;

    // The audio task shares the SPI card. Give it priority when the input
    // buffer is filling, and space directory reads further apart for SD audio.
    if (sdPlaybackActive &&
        (!playbackState.running || !playbackState.bufferCapacity ||
         playbackState.bufferFilled < playbackState.bufferCapacity / 2)) return;

    static uint32_t lastRead = 0;
    if (sdPlaybackActive && now - lastRead < 80u) return;
    lastRead = now;
    bool directory = false;

    if (!sdMusicSearch.empty()) {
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
        return;
    }

    if (!sdBrowserDirectory) {
        sdBrowserDirectory = SD.open(sdBrowserPath, FILE_READ);
        if (!sdBrowserDirectory || !sdBrowserDirectory.isDirectory()) {
            sdBrowserDirectory.close();
            sdBrowserError = "Could not open folder";
            sdBrowserLoading = false;
            drawSdBrowserScreen();
        }
        return;
    }

    const String path = sdBrowserDirectory.getNextFileName(&directory);
    if (!path.isEmpty()) {
        if (!isVisibleSdEntry(path, directory)) return;
        if (sdBrowserSkipped < sdBrowserOffset) {
            ++sdBrowserSkipped;
            return;
        }
        if (sdBrowserCount < SD_CARDS_PER_PAGE) {
            SdBrowserEntry& entry = sdBrowserEntries[sdBrowserCount++];
            strlcpy(entry.path, path.c_str(), sizeof(entry.path));
            entry.directory = directory;
            return;
        }
        strlcpy(sdBrowserNextEntry.path, path.c_str(), sizeof(sdBrowserNextEntry.path));
        sdBrowserNextEntry.directory = directory;
        sdBrowserHasNext = true;
    } else {
        sdBrowserDirectory.close();
    }
    sdBrowserLoading = false;
    drawSdBrowserScreen();
}
}

void setScreenMode(ScreenMode mode) {
    if (mode == currentScreen) return;
    volumePanelOpen = false;
    volumeDragging = false;
    if (currentScreen == SCREEN_MENU) {
        display.waitDMA();
        for (auto& tile : menuTileSprites) tile.deleteSprite();
        menuCarouselFrame.deleteSprite();
        menuTileCacheReady = false;
        menuCarouselFrameReady = false;
    }
    if (currentScreen == SCREEN_SD_BROWSER) sdBrowserDirectory.close();
    currentScreen = mode;
    if (mode == SCREEN_MENU) initMenuCarousel();
}

void drawMenuScreen() {
    setScreenMode(SCREEN_MENU);
    clampMenuScrollPosition();
    menuDisplayedPage = -1;

    drawBrowserHeading("Radios");
    invalidateMenuTileCache();
    drawMenuCarousel();
}

void drawSdBrowserScreen() {
    if (currentScreen != SCREEN_SD_BROWSER) {
        setScreenMode(SCREEN_SD_BROWSER);
        resetSdBrowserPage(sdBrowserOffset);
    }
    drawBrowserHeading("SD card");
    if (strcmp(sdBrowserPath, "/") != 0) {
        display.setClipRect(83, 31, 159, 22);
        display.drawString(sdEntryName(sdBrowserPath), 83, 34);
        display.clearClipRect();
        display.fillRoundRect(250, 32, 57, 22, 9, BROWSER_PANEL);
        display.drawString("Up", 271, 35);
    }
    if (sdBrowserError) display.drawString(sdBrowserError, 20, 154);
    else if (sdBrowserLoading) display.drawString("Loading folder...", 12, 143);
    else if (!sdBrowserCount) display.drawString("This folder is empty", 12, 143);
    if (sdBrowserLoading) return;

    for (size_t i = 0; i < sdBrowserCount; ++i) {
        const SdBrowserEntry& entry = sdBrowserEntries[i];
        const int x = MENU_CARD_X + i * MENU_CARD_STRIDE;
        const int y = MENU_CARD_Y;
        const bool playing = sdPlaybackActive && strcmp(entry.path, sdPlaybackPath) == 0;
        display.fillRoundRect(x, y, MENU_CARD_SIZE, MENU_CARD_SIZE, 10, BROWSER_PANEL);
        display.drawRoundRect(x, y, MENU_CARD_SIZE, MENU_CARD_SIZE, 10,
                              playing ? BROWSER_CORAL : BROWSER_BORDER);
        if (entry.directory) {
            display.fillRoundRect(x + 20, y + 29, 26, 12, 3, BROWSER_CORAL);
            display.fillRoundRect(x + 20, y + 35, 42, 24, 4, BROWSER_CORAL);
        } else {
            display.fillCircle(x + 41, y + 41, 22, BROWSER_CORAL);
            display.fillTriangle(x + 36, y + 31, x + 36, y + 51,
                                 x + 51, y + 41, BROWSER_PANEL);
        }
        const char* name = sdEntryName(entry.path);
        display.setClipRect(x, y + MENU_CARD_SIZE, MENU_CARD_SIZE + 4, 20);
        display.drawString(name, x, y + MENU_CARD_SIZE + 2);
        display.clearClipRect();
    }
    display.setTextColor(BROWSER_CORAL, BROWSER_BACKGROUND);
    if (sdBrowserOffset) display.drawString("<", 5, 154);
    if (sdBrowserHasNext) display.drawString(">", 304, 154);
    if ((sdBrowserOffset || sdBrowserHasNext) && !sdBrowserError) {
        display.setTextDatum(top_center);
        display.drawString("Swipe to browse", 160, 154);
        display.setTextDatum(top_left);
    }
}

void drawWiFiResetConfirmation() {
    display.fillRoundRect(WIFI_RESET_DIALOG_X, WIFI_RESET_DIALOG_Y,
                          WIFI_RESET_DIALOG_WIDTH, WIFI_RESET_DIALOG_HEIGHT,
                          8, 0x2104);
    display.drawRoundRect(WIFI_RESET_DIALOG_X, WIFI_RESET_DIALOG_Y,
                          WIFI_RESET_DIALOG_WIDTH, WIFI_RESET_DIALOG_HEIGHT,
                          8, TFT_ORANGE);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.setTextDatum(middle_center);
    display.setTextColor(TFT_WHITE, 0x2104);
    display.drawString("Reset Wi-Fi?", 160, 61);
    display.drawString(wifiResetFailed
                           ? "Could not erase credentials"
                           : "Erase saved network and password?",
                       160, 84);
    display.fillRoundRect(40, 106, 112, 38, 5, 0x4208);
    display.drawRoundRect(40, 106, 112, 38, 5, TFT_LIGHTGREY);
    display.fillRoundRect(168, 106, 112, 38, 5, 0xA000);
    display.drawRoundRect(168, 106, 112, 38, 5, TFT_RED);
    display.setTextColor(TFT_WHITE, 0x4208);
    display.drawString("Cancel", 96, 125);
    display.setTextColor(TFT_WHITE, 0xA000);
    display.drawString("Reset", 224, 125);
    display.setTextDatum(top_left);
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
    if (opening) {
        display.fillRect(0, 31, 320, 139, BROWSER_BACKGROUND);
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
                          SETTINGS_BUTTON_HEIGHT, 14, BROWSER_BORDER);
    display.setTextDatum(middle_center);
    display.setTextColor(text, fill);
    const int center = x + SETTINGS_BUTTON_WIDTH / 2;
    display.drawString(firstLine, center, 82);
    display.drawString(secondLine, center, 104);
    display.setTextDatum(top_left);
}

void drawWiFiSetupScreen() {
    setScreenMode(SCREEN_WIFI_SETUP);
    display.fillRect(0, 31, 320, 139, TFT_BLACK);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.setTextColor(TFT_WHITE, TFT_BLACK);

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
    drawSettingsButton(WIFI_RESET_BUTTON_X, BROWSER_PANEL, TFT_WHITE, "Wi-Fi", "reset");
    const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
    const bool checking = update.state == FirmwareUpdateState::Checking;
    const bool available = update.state == FirmwareUpdateState::Available;
    drawSettingsButton(FIRMWARE_UPDATE_BUTTON_X,
                       checking ? BROWSER_PANEL : BROWSER_CORAL,
                       checking ? TFT_LIGHTGREY : BROWSER_PANEL,
                       checking ? "Checking" : available ? "Install" : "Check",
                       available ? "update" : "updates");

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
            snprintf(updateMessage, sizeof(updateMessage), "Firmware is up to date");
            break;
        case FirmwareUpdateState::Installing:
            snprintf(updateMessage, sizeof(updateMessage), "Installing update; restarting...");
            break;
        case FirmwareUpdateState::Failed:
            snprintf(updateMessage, sizeof(updateMessage), "Update check failed");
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

    if (wifiResetConfirmationVisible) {
        drawWiFiResetConfirmation();
    } else if (firmwareInstallConfirmationVisible) {
        drawFirmwareInstallConfirmation();
    }
}

void refreshFirmwareUpdateDisplay() {
    if (currentScreen != SCREEN_WIFI_SETUP || wifiResetConfirmationVisible) return;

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

        DIAGNOSTICS_LOG(Serial.println("[Touch] Opening menu"));
        drawMenuScreen();

    } else if (currentScreen == SCREEN_MENU && sdMusicAvailable) {
        drawSdBrowserScreen();
    } else if (currentScreen == SCREEN_MENU || currentScreen == SCREEN_SD_BROWSER) {
        drawWiFiSetupScreen();

    } else {

        wifiResetConfirmationVisible = false;
        wifiResetFailed = false;
        firmwareInstallConfirmationVisible = false;
        if (radioIsPlaying()) {
            DIAGNOSTICS_LOG(Serial.println("[Touch] Returning to radio"));
            drawMainScreen();
        } else {
            DIAGNOSTICS_LOG(Serial.println("[Touch] Returning to radio selection"));
            drawMenuScreen();
        }
    }
}

// ==========================================
// TOUCH INITIALIZATION
// ==========================================
void initTouch() {

    DIAGNOSTICS_LOG(Serial.println("[Touch] Initializing..."));

    touch.setPins(TOUCH_RST, TOUCH_IRQ);

    // The T-Display-S3 usually uses CST816; CST328 is the fallback
    touchInitialized = touch.begin(
        Wire,
        CST816_SLAVE_ADDRESS,
        TOUCH_SDA,
        TOUCH_SCL
    );

    // Try CST328 family if CST816 was not detected
    if (!touchInitialized) {

        touchInitialized = touch.begin(
            Wire,
            CST328_SLAVE_ADDRESS,
            TOUCH_SDA,
            TOUCH_SCL
        );
    }

    if (!touchInitialized) {
        DIAGNOSTICS_LOG(Serial.println("[Touch] Controller NOT found"));
        return;
    }

    DIAGNOSTICS_LOG(Serial.printf(
        "[Touch] Controller: %s\n",
        touch.getModelName()
    ));

    // Coordinate from LilyGO example
    touch.setCenterButtonCoordinate(85, 360);

    touch.setHomeButtonCallback(
        onHomeButton, nullptr
    );

    // Required for regular polling on CST816
    touch.disableAutoSleep();

    DIAGNOSTICS_LOG(Serial.println("[Touch] Ready"));
}

// ==========================================
// TOUCH MONITORING
// ==========================================
void selectRadio(size_t stationIndex) {
    if (stationIndex >= radioStationCount) return;

    radioPlaybackStopped = false;
    sdPlaybackActive = false;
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
        runPlayerCommand([volume](Audio& audio) { audio.setVolume(volume); });
        drawVolumeLevel();
    }

    menuMotionActive = false;
    menuSnapActive = false;
    resetCodecBadge();
    selectedStationIndex = -1;
    lastRadioAttempt = 0;
    trackArtist[0] = '\0';
    trackTitle[0] = '\0';
    streamStationName[0] = '\0';

    if (!audioInitialized) setRadioStatus("I2S initialization failed");
    else if (!wifiConnected) setRadioStatus("Waiting for WiFi");
    else setRadioStatus("Connecting to radio");
    drawMainScreen();

    // Closing the previous stream can block. Show the selection first,
    // then discard any metadata the old stream delivered during the switch.
    if (audioInitialized) stopPlayerAudio();
    portENTER_CRITICAL(&audioInfoMux);
    pendingStationNameUpdate = false;
    pendingStreamTitleUpdate = false;
    portEXIT_CRITICAL(&audioInfoMux);

    DIAGNOSTICS_LOG(Serial.printf("[Radio] Selected: %s\n",
                  radioStations[stationIndex].name));
}

void handleWiFiSetupPress(uint16_t screenX, uint16_t screenY) {
    DIAGNOSTICS_LOG(Serial.printf("[Touch] Wi-Fi screen press x=%u y=%u dialog=%u\n",
                  screenX, screenY, wifiResetConfirmationVisible));

    if (wifiResetConfirmationVisible) {
        if (screenY >= 98 && screenY < 153 &&
            screenX >= 34 && screenX < 158) {
            DIAGNOSTICS_LOG(Serial.println("[Touch] Wi-Fi reset cancelled"));
            wifiResetConfirmationVisible = false;
            wifiResetFailed = false;
            drawWiFiSetupScreen();
        } else if (screenY >= 98 && screenY < 153 &&
                   screenX >= 162 && screenX < 286) {
            DIAGNOSTICS_LOG(Serial.println("[Touch] Wi-Fi reset confirmed"));
            if (eraseSavedWiFiCredentials()) {
                DIAGNOSTICS_LOG(Serial.println("[WiFi] Credentials erased; rebooting"));
                display.fillScreen(TFT_BLACK);
                display.setTextColor(TFT_WHITE, TFT_BLACK);
                display.drawString("Wi-Fi reset; rebooting", 10, 70);
                delay(500);
                ESP.restart();
            } else {
                wifiResetFailed = true;
                drawWiFiSetupScreen();
            }
        } else {
            DIAGNOSTICS_LOG(Serial.println("[Touch] Wi-Fi dialog press outside buttons"));
        }
        return;
    }

    if (firmwareInstallConfirmationVisible) {
        if (screenY >= 112 && screenY < 157 &&
            screenX >= 28 && screenX < 154) {
            firmwareInstallConfirmationVisible = false;
            drawWiFiSetupScreen();
        } else if (screenY >= 112 && screenY < 157 &&
                   screenX >= 166 && screenX < 292) {
            firmwareInstallConfirmationVisible = false;
            if (!queueFirmwareUpdateInstall()) {
                snprintf(firmwareUpdateTouchMessage,
                         sizeof(firmwareUpdateTouchMessage),
                         "Could not start firmware installation");
                drawWiFiSetupScreen();
            }
        }
        return;
    }

    if (screenX >= WIFI_RESET_BUTTON_X &&
        screenX < WIFI_RESET_BUTTON_X + SETTINGS_BUTTON_WIDTH &&
        screenY >= WIFI_SETUP_BUTTON_Y &&
        screenY < WIFI_SETUP_BUTTON_Y + SETTINGS_BUTTON_HEIGHT) {
        DIAGNOSTICS_LOG(Serial.println("[Touch] Opening Wi-Fi reset confirmation"));
        wifiResetConfirmationVisible = true;
        wifiResetFailed = false;
        drawWiFiSetupScreen();
    } else if (screenX >= FIRMWARE_UPDATE_BUTTON_X &&
               screenX < FIRMWARE_UPDATE_BUTTON_X + SETTINGS_BUTTON_WIDTH &&
               screenY >= WIFI_SETUP_BUTTON_Y &&
               screenY < WIFI_SETUP_BUTTON_Y + SETTINGS_BUTTON_HEIGHT) {
        const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
        firmwareUpdateTouchMessage[0] = '\0';
        if (update.state == FirmwareUpdateState::Available) {
            firmwareInstallConfirmationVisible = true;
        } else if (update.state != FirmwareUpdateState::Checking &&
                   update.state != FirmwareUpdateState::Installing) {
            struct tm timeInfo;
            if (!WiFi.isConnected()) {
                snprintf(firmwareUpdateTouchMessage,
                         sizeof(firmwareUpdateTouchMessage),
                         "Connect Wi-Fi to check for updates");
            } else if (!readLocalClock(timeInfo)) {
                snprintf(firmwareUpdateTouchMessage,
                         sizeof(firmwareUpdateTouchMessage),
                         "Wait for time sync before checking");
            } else if (!queueFirmwareUpdateCheck()) {
                snprintf(firmwareUpdateTouchMessage,
                         sizeof(firmwareUpdateTouchMessage),
                         "Could not start update check");
            }
        }
        drawWiFiSetupScreen();
    }
}

void handleSdBrowserGesture(int x, int y, int deltaX) {
    if (abs(deltaX) >= MENU_SWIPE_THRESHOLD) {
        if (sdBrowserLoading) return;
        if (deltaX < 0 && sdBrowserHasNext) {
            sdBrowserOffset += SD_CARDS_PER_PAGE;
            sdBrowserSkipped = sdBrowserOffset;
            sdBrowserEntries[0] = sdBrowserNextEntry;
            sdBrowserCount = 1;
            sdBrowserLoading = true;
            sdBrowserHasNext = false;
            sdBrowserError = nullptr;
        } else if (deltaX > 0 && sdBrowserOffset) {
            resetSdBrowserPage(sdBrowserOffset - SD_CARDS_PER_PAGE);
        } else {
            return;
        }
    } else if (x >= 250 && x < 307 && y >= 31 && y < MENU_CARD_Y &&
               strcmp(sdBrowserPath, "/") != 0) {
        char* slash = strrchr(sdBrowserPath, '/');
        if (slash == sdBrowserPath) ++slash;
        *slash = '\0';
        resetSdBrowserPage(0);
    } else {
        if (sdBrowserLoading || x < MENU_CARD_X || y < MENU_CARD_Y ||
            y >= MENU_CARD_Y + MENU_CARD_SIZE + 24) return;
        const int column = (x - MENU_CARD_X) / MENU_CARD_STRIDE;
        if (static_cast<size_t>(column) >= sdBrowserCount ||
            (x - MENU_CARD_X) % MENU_CARD_STRIDE >= MENU_CARD_SIZE) return;
        const SdBrowserEntry& entry = sdBrowserEntries[column];
        if (entry.directory) {
            strlcpy(sdBrowserPath, entry.path, sizeof(sdBrowserPath));
            resetSdBrowserPage(0);
        } else {
            if (sdPlaybackActive && strcmp(entry.path, sdPlaybackPath) == 0) {
                drawMainScreen();
                return;
            }
            File track = SD.open(entry.path, FILE_READ);
            const bool playable = track && !track.isDirectory() && track.size() > 0;
            track.close();
            if (playable && playSdFile(entry.path)) return;
            sdBrowserError = playable ? "Could not play this file" : "File missing or empty";
        }
    }
    drawSdBrowserScreen();
}

void updateTouch() {

    if (!touchInitialized) return;
    if (getFirmwareUpdateSnapshot().state == FirmwareUpdateState::Installing) return;

    uint32_t now = millis();

    if (now - lastTouchCheck < TOUCH_SCAN_MS) {
        return;
    }

    lastTouchCheck = now;

    // Also triggers the Home callback.
    const TouchPoints& points = touch.getTouchPoints();

    if (homePending) {

        if (currentScreen == SCREEN_WIFI_SETUP) {
            DIAGNOSTICS_LOG(Serial.println("[Touch] Wi-Fi screen received home-button event"));
        }
        homePending = false;
        menuTouchActive = false;
        wifiSetupTouchActive = false;
        menuIgnoreTouchUntilRelease = points.hasPoints();
        menuMotionActive = false;

        if (now - lastHomeToggle >=
            TOUCH_DEBOUNCE_MS) {

            lastHomeToggle = now;
            toggleScreen();
        }
        return;
    }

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
        if (!volumeDragging && x >= VOLUME_BUTTON_X && x < VOLUME_BUTTON_X + VOLUME_BUTTON_WIDTH &&
            y >= VOLUME_BUTTON_Y && y < VOLUME_BUTTON_Y + VOLUME_BUTTON_HEIGHT) {
            volumePanelOpen = !volumePanelOpen;
            menuIgnoreTouchUntilRelease = true;
            drawMainScreen();
        } else if (volumeDragging || (volumePanelOpen && x >= MAIN_ICON_X &&
                   abs(static_cast<int>(y) - VOLUME_TRACK_Y) <= 20)) {
            volumeDragging = true;
            const int width = VOLUME_TRACK_RIGHT - VOLUME_TRACK_LEFT;
            const int offset = constrain(static_cast<int>(x) - VOLUME_TRACK_LEFT, 0, width);
            setPlayerVolume((offset * playbackState.volumeSteps + width / 2) / width);
        } else {
            menuIgnoreTouchUntilRelease = true;
        }
        return;
    }

    if (currentScreen == SCREEN_SD_BROWSER) {
        if (points.hasPoints()) {
            uint16_t x, y;
            getScreenTouchPosition(points, x, y);
            if (!menuTouchActive) {
                menuTouchActive = true;
                menuTouchStartX = x;
                menuTouchStartY = y;
            }
            menuTouchLastX = x;
        } else if (menuTouchActive) {
            menuTouchActive = false;
            handleSdBrowserGesture(menuTouchStartX, menuTouchStartY,
                                   menuTouchLastX - menuTouchStartX);
        }
        return;
    }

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
            menuTouchStartScrollPx = menuScrollPositionPx;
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
                const float oldPosition = menuScrollPositionPx;
                menuScrollPositionPx =
                    menuTouchStartScrollPx -
                    (static_cast<int>(screenX) - menuTouchStartX);
                clampMenuScrollPosition();

                const uint32_t elapsed = dragStarted
                    ? now - menuTouchStartAt
                    : now - previousSampleAt;
                if (elapsed) {
                    const float sampleVelocity =
                        (menuScrollPositionPx - oldPosition) / elapsed;
                    menuScrollVelocity =
                        menuScrollVelocity * 0.35f +
                        sampleVelocity * 0.65f;
                }
                if (menuScrollPositionPx == oldPosition) {
                    menuScrollVelocity = 0.0f;
                }
                if (static_cast<int>(menuScrollPositionPx) != static_cast<int>(oldPosition)) {
                    drawMenuCarousel();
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
        } else if (menuTouchStartY >= MENU_CARD_Y &&
                   menuTouchStartY < MENU_CARD_Y + MENU_CARD_SIZE &&
                   menuTouchStartX >= MENU_CARD_X) {
            const float contentX =
                menuTouchStartX - MENU_CARD_X + menuScrollPositionPx;
            if (contentX >= 0.0f) {
                const size_t stationIndex =
                    static_cast<size_t>(contentX / MENU_CARD_STRIDE);
                const int cardOffset =
                    static_cast<int>(contentX) % MENU_CARD_STRIDE;
                if (stationIndex < radioStationCount &&
                    cardOffset < MENU_CARD_SIZE) {
                    selectRadio(stationIndex);
                }
            }
        }
    }
}

void updateMenuMotion(uint32_t now) {
    if (!menuMotionActive) return;
    if (currentScreen != SCREEN_MENU || menuTouchActive) {
        menuMotionActive = false;
        return;
    }
    if (now - menuMotionLastAt < MENU_MOTION_FRAME_MS) return;

    uint32_t elapsed = now - menuMotionLastAt;
    menuMotionLastAt = now;
    if (elapsed > 50) elapsed = 50;

    const int oldScrollPx = static_cast<int>(menuScrollPositionPx);
    if (!menuSnapActive) {
        const float proposedPosition =
            menuScrollPositionPx + menuScrollVelocity * elapsed;
        menuScrollPositionPx = proposedPosition;
        clampMenuScrollPosition();
        if (menuScrollPositionPx != proposedPosition) {
            menuScrollVelocity = 0.0f;
        } else {
            menuScrollVelocity *= std::exp(
                -static_cast<float>(elapsed) / 220.0f);
        }

        if (fabsf(menuScrollVelocity) < 0.06f) {
            const size_t maxFirstStation =
                radioStationCount > MENU_VISIBLE_STATIONS
                    ? radioStationCount - MENU_VISIBLE_STATIONS
                    : 0;
            const float maxScroll =
                static_cast<float>(maxFirstStation * MENU_CARD_STRIDE);
            menuSnapTargetPx = static_cast<float>(
                static_cast<int>(
                    menuScrollPositionPx / MENU_CARD_STRIDE + 0.5f) *
                MENU_CARD_STRIDE);
            if (menuSnapTargetPx > maxScroll) {
                menuSnapTargetPx = maxScroll;
            }
            menuSnapActive = true;
        }
    } else {
        const float distance = menuSnapTargetPx - menuScrollPositionPx;
        menuScrollPositionPx += distance *
            (1.0f - std::exp(-static_cast<float>(elapsed) / 90.0f));
        if (fabsf(distance) < 0.5f) {
            menuScrollPositionPx = menuSnapTargetPx;
            menuMotionActive = false;
        }
        clampMenuScrollPosition();
    }

    if (static_cast<int>(menuScrollPositionPx) != oldScrollPx) {
        drawMenuCarousel();
    }
}

// ==========================================
// WIFI INITIALIZATION
// ==========================================
void initWiFi() {

    DIAGNOSTICS_LOG(Serial.println("[WiFi] Initializing..."));

    loadDeviceHostname();
    WiFi.persistent(false);
    WiFi.onEvent(onWifiEvent);
    if (!WiFi.setHostname(deviceHostname)) {
        DIAGNOSTICS_LOG(Serial.printf("[WiFi] Could not set hostname: %s\n",
                      deviceHostname));
    }
    WiFi.setAutoReconnect(false);

    lastWifiAttempt = millis();

    if (loadSavedWiFiCredentials()) {
        WiFi.mode(WIFI_STA);
        DIAGNOSTICS_LOG(Serial.printf("[WiFi] Connecting to saved network: %s\n",
                      configuredWiFiSSID));
        WiFi.begin(configuredWiFiSSID, configuredWiFiPassword);
    }
}

// ==========================================
// NTP MONITORING
// ==========================================
void printNtpSync(const char* event, const NtpSyncRecord& sync) {
    struct tm utc;
    char timestamp[32];
    gmtime_r(&sync.time, &utc);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S UTC", &utc);
    DIAGNOSTICS_LOG(Serial.printf("[NTP] %s #%lu at %s from %s\n", event,
                  static_cast<unsigned long>(sync.count), timestamp, sync.server));
}

void onNtpSync(struct timeval* tv) {
    // This callback runs inside lwIP's receive handler for the accepted reply.
    NtpSyncRecord sync = {};
    sync.time = tv->tv_sec;
    char address[IPADDR_STRLEN_MAX] = "unknown address";
    const char* hostname = nullptr;
    if (ip_current_netif()) {
        const ip_addr_t* peer = ip_current_src_addr();
        ipaddr_ntoa_r(peer, address, sizeof(address));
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

void printNtpDiagnostics() {
    portENTER_CRITICAL(&ntpSyncMux);
    const NtpSyncRecord sync = lastNtpSync;
    portEXIT_CRITICAL(&ntpSyncMux);
    if (sync.count) {
        printNtpSync("Last sync", sync);
    } else {
        DIAGNOSTICS_LOG(Serial.println(wifiConnected ? "[NTP] Waiting for first sync"
                                     : "[NTP] Waiting for Wi-Fi"));
    }
}

// ==========================================
// WIFI MONITORING
// ==========================================
void updateWiFi() {

    uint32_t now = millis();

    if (wifiProvisioningConnectPending &&
        static_cast<int32_t>(now - wifiProvisioningConnectAt) >= 0) {
        wifiProvisioningConnectPending = false;
        WiFi.mode(WIFI_AP_STA);
        WiFi.disconnect(false, false);
        WiFi.begin(pendingWiFiSSID, pendingWiFiPassword);
        wifiProvisioningConnectInProgress = true;
        wifiProvisioningConnectStartedAt = now;
        lastWifiAttempt = now;
        DIAGNOSTICS_LOG(Serial.printf("[WiFi] Connecting to configured network: %s\n",
                      pendingWiFiSSID));
    }

    if (wifiProvisioningRestartAt &&
        static_cast<int32_t>(now - wifiProvisioningRestartAt) >= 0) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Setup successful; rebooting to use saved network"));
        delay(100);
        ESP.restart();
    }

    if (now - lastWifiCheck < 1000) {
        return;
    }

    lastWifiCheck = now;

    bool connected = WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress();
    if (wifiProvisioningConnectInProgress) {
        if (connected) {
            if (storeWiFiCredentials(pendingWiFiSSID, pendingWiFiPassword)) {
                wifiProvisioningRestartAt = now + 3000;
                DIAGNOSTICS_LOG(Serial.println("[WiFi] Credentials saved; restarting in 3 seconds"));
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
            DIAGNOSTICS_LOG(Serial.println(wifiProvisioningError));
        }
    }

    if (connected != wifiConnected) {

        wifiConnected = connected;

        if (connected) {

            DIAGNOSTICS_LOG(Serial.printf(
                "[WiFi] Connected: %s\n",
                WiFi.localIP().toString().c_str()
            ));
            DIAGNOSTICS_LOG(Serial.printf(
                "[Web] Open http://%s/ to edit radios\n",
                WiFi.localIP().toString().c_str()
            ));

            DIAGNOSTICS_LOG(Serial.printf(
                "[WiFi] Hostname: %s\n",
                WiFi.getHostname()
            ));

            if (!wifiAPActive) {
                startNetworkClock();
                lastRadioAttempt = 0;
                if (!sdPlaybackActive && requestedStationIndex == NO_STATION && audioInitialized) {
                    setRadioStatus(radioStationCount ? "Select a station" : "No radios configured");
                }
            }

        } else if (!sdPlaybackActive) {
            DIAGNOSTICS_LOG(Serial.println("[WiFi] Connection lost"));
            DIAGNOSTICS_LOG(Serial.println("[NTP] Waiting for Wi-Fi to reconnect"));
            lastRadioAttempt = 0;
            if (audioInitialized) {
                stopPlayerAudio();
            }
            selectedStationIndex = -1;
            radioPlaybackScreenPending = true;
            streamStationName[0] = '\0';
            trackArtist[0] = '\0';
            trackTitle[0] = '\0';
            portENTER_CRITICAL(&audioInfoMux);
            pendingStationNameUpdate = false;
            pendingStreamTitleUpdate = false;
            portEXIT_CRITICAL(&audioInfoMux);
            setRadioStatus("Waiting for WiFi");
            if (currentScreen == SCREEN_MAIN) {
                drawMenuScreen();
            }
        }

        drawWifiStatus();
        lastWifiDraw = now;
    }

    if (now - lastWifiDraw >= 5000) {
        lastWifiDraw = now;
        drawWifiStatus();
    }

    if (!connected &&
        !wifiAPActive &&
        now - lastWifiAttempt >= WIFI_RETRY_MS) {

        lastWifiAttempt = now;
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Reconnecting..."));
        WiFi.reconnect();
    }
}

// ==========================================
// AUDIO INITIALIZATION
// ==========================================
bool initAudio() {
    if (!startAudioPlaybackTask()) {
        Serial.println("[Audio] Could not start playback task");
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
        initialized = audio.setPinout(PIN_BCLK, PIN_LRCK, PIN_SDATA, PIN_MCLK);
        if (initialized) {
            audio.setAudioTaskCore(1);
            audio.setOutputSampleRate(Audio::SR_48000);
            audio.setVolume(15);
        }
    });
    audioInitialized = initialized;
    playbackState = audioPlaybackState();

    if (audioInitialized) {
        DIAGNOSTICS_LOG(Serial.println("[I2S] Radio audio output initialized"));
        setRadioStatus("I2S ready; waiting for WiFi");

    } else {
        DIAGNOSTICS_LOG(Serial.println("[I2S] Radio audio output initialization failed"));
        setRadioStatus("I2S initialization failed");
    }

    return audioInitialized;
}

void initSdCard() {
    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);
    SPI.begin(PIN_SD_CLK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
    // High-resolution tracks can exhaust the throughput of a 4 MHz SPI bus.
    for (const uint32_t frequency : {20000000u, 10000000u, 4000000u}) {
        if (!SD.begin(PIN_SD_CS, SPI, frequency)) continue;
        sdCardReady = true;
        // The firmware only reads this card. Cache the FAT free-space scan
        // before playback so directory requests never hold up SD refills.
        sdCardBytes = SD.cardSize();
        sdTotalBytes = SD.totalBytes();
        sdUsedBytes = SD.usedBytes();
        Serial.printf("[SD] Mounted at %lu MHz; card capacity is %llu MiB\n",
                      static_cast<unsigned long>(frequency / 1000000),
                      static_cast<unsigned long long>(sdCardBytes / (1024 * 1024)));
        return;
    }
    Serial.println("[SD] Mount failed; check the card and SPI wiring");
}

bool playSdFile(const char* path) {
    if (!audioInitialized || !sdCardReady || !path || !path[0]) {
        setRadioStatus("SD audio is unavailable");
        return false;
    }

    radioPlaybackStopped = false;
    sdPlaybackActive = false;
    selectedStationIndex = -1;
    lastRadioAttempt = millis();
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
    String suffix(path);
    suffix.toLowerCase();
    const bool flac = suffix.endsWith(".flac");
    const bool m4a = suffix.endsWith(".m4a");
    const bool mayBeAlac = m4a || suffix.endsWith(".alac") || suffix.endsWith(".caf");
    const char *error = nullptr;
    bool openedAlac = false;
    runPlayerCommand([&](Audio& audio) {
        openedAlac = mayBeAlac && connectAlacSd(audio, path, m4a, error);
        if (!openedAlac && !error) {
            audio.setOutputSampleRate(flac ? Audio::SR_ORIGIN : Audio::SR_48000);
            if (!audio.connecttoFS(SD, path)) error = "Could not open SD audio file";
        }
        // Metadata and cover staging can read SD and write flash. Finish
        // those startup operations before feeding the new track.
        if (!error) setAudioFeeding(false);
    });
    sdAlacPlayback = openedAlac;
    if (error) {
        finishSdPlayback(error);
        return false;
    }
    sdPcmFormat = {};
    if (sdAlacPlayback) sdPcmFormat = playbackState.alacFormat;
    else if (flac) sdPcmFormat = readFlacPcmFormat(path);
    strlcpy(sdPlaybackPath, path, sizeof(sdPlaybackPath));
    const char* fileName = strrchr(path, '/');
    strlcpy(sdPlaybackName, fileName ? fileName + 1 : path,
            sizeof(sdPlaybackName));
    prepareSdArtwork(path);
    ++sdPlaybackId;
    sdPlaybackOffset = 0;
    sdDmaBacklogStart = playbackState.dmaBacklogRecoveries;
    sdPlaybackActive = true;
    radioPlaybackScreenPending = false;
    setRadioStatus("Playing from SD card");
    drawMainScreen();

    sdPlaybackStartedAt = millis();
    runPlayerCommand([](Audio&) { setAudioFeeding(true); });
    return true;
}

void updateRadio() {
    if (getFirmwareUpdateSnapshot().state == FirmwareUpdateState::Installing) return;
    saveStationVolumesIfDue(millis());
    if (!audioInitialized) return;

    if (sdPlaybackActive && sdAlacPlayback && playbackState.alacReadFailed) {
        stopPlayerAudio();
        finishSdPlayback("ALAC packet read or decode failed");
    }
    updateAudioMetadata();
    const uint32_t now = millis();
    if (sdPlaybackActive && !playbackState.running &&
        now - sdPlaybackStartedAt >= 2000) {
        finishSdPlayback("SD playback finished");
    }
    if (wifiConnected && selectedStationIndex >= 0 && !playbackState.running) {
        selectedStationIndex = -1;
        radioPlaybackScreenPending = true;
        lastRadioAttempt = now;
        resetCodecBadge();
        streamStationName[0] = '\0';
        trackArtist[0] = '\0';
        trackTitle[0] = '\0';
        setRadioStatus("Stream stopped; retrying");
        if (currentScreen == SCREEN_MAIN) drawMenuScreen();
    }

    if (!radioPlaybackStopped && wifiConnected &&
        !sdPlaybackActive && requestedStationIndex < radioStationCount &&
        selectedStationIndex < 0 &&
        (lastRadioAttempt == 0 ||
         now - lastRadioAttempt >= RADIO_RETRY_MS)) {
        lastRadioAttempt = now;
        setRadioStatus("Connecting to radio");

        sdAlacPlayback = false;
        const char* url = radioStations[requestedStationIndex].url;
        bool connected = false;
        runPlayerCommand([&](Audio& audio) {
            audio.setOutputSampleRate(Audio::SR_48000);
            connected = audio.connecttohost(url);
        });
        if (connected) {
            selectedStationIndex = requestedStationIndex;
            DIAGNOSTICS_LOG(Serial.printf("[Radio] Connecting to %s\n",
                          radioStations[requestedStationIndex].name));
            setRadioStatus("Buffering stream");
        } else {
            selectedStationIndex = -1;
            DIAGNOSTICS_LOG(Serial.printf("[Radio] Connection failed: %s\n",
                          radioStations[requestedStationIndex].name));
            setRadioStatus("Connection failed; retrying");
        }
    }

    if (radioPlaybackScreenPending && radioIsPlaying()) {
        radioPlaybackScreenPending = false;
        if (currentScreen == SCREEN_MENU) {
            DIAGNOSTICS_LOG(Serial.println("[Radio] Stream active; opening playback screen"));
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

    display.begin(1);
    display.setFont(&lgfx::fonts::Font2);
    display.setTextSize(1);
    display.fillScreen(TFT_BLACK);

    wifiTopBarSprite.setPsram(true);
    wifiTopBarSprite.setColorDepth(4);
    wifiTopBarSpriteReady =
        wifiTopBarSprite.createSprite(320, 30) && wifiTopBarSprite.getPalette();
    if (wifiTopBarSpriteReady) {
        for (size_t i = 0; i < sizeof(TOP_BAR_COLORS) / sizeof(TOP_BAR_COLORS[0]); ++i) {
            wifiTopBarSprite.setPaletteColor(i, TOP_BAR_COLORS[i]);
        }
    } else {
        wifiTopBarSprite.deleteSprite();
        DIAGNOSTICS_LOG(Serial.println("[Display] Top-bar sprite allocation failed"));
    }

    mainTextSprite.setColorDepth(1);
    mainTextSpriteReady = mainTextSprite.createSprite(
        MAIN_TEXT_WIDTH, MAIN_TEXT_HEIGHT) && mainTextSprite.getPalette();
    if (mainTextSpriteReady) {
        mainTextSprite.setBitmapColor(TFT_WHITE, TFT_BLACK);
    } else {
        mainTextSprite.deleteSprite();
        DIAGNOSTICS_LOG(Serial.println("[Display] Text sprite allocation failed"));
    }

    drawClock();
    drawWifiStatus();

    display.drawFastHLine(
        10, 30, 300, TFT_DARKGREY
    );

}

// ==========================================
// SETUP
// ==========================================
void setup() {

    Serial.begin(115200);
    Preferences preferences;
    if (preferences.begin(DIAGNOSTICS_NAMESPACE, true)) {
        serialDiagnosticsEnabled.store(preferences.getBool(DIAGNOSTICS_KEY, false));
        preferences.end();
    }
    DIAGNOSTICS_LOG(Serial.println("=== ESP32 WEB RADIO ==="));

    initWiFi();
    initRadioIconCache();
    loadRadioStations();
    indexStationIcons();
    initDisplay();
    initTouch();
    loadTimeSettings();
    esp_sntp_set_time_sync_notification_cb(onNtpSync);
    if (wifiCredentialsConfigured) {
        drawMenuScreen();
    } else {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] No saved network; scanning before setup"));
        scanNearbyWiFiNetworks();
        startWiFiProvisioning();
        drawWiFiSetupScreen();
    }
    startRadioWebServer();
    initAudio();
    initSdCard();
    if (sdCardReady) {
        File root = SD.open("/", FILE_READ);
        if (root && root.isDirectory()) sdMusicSearch.push_back(std::move(root));
    }
    startFirmwareUpdateWorker();
}

// ==========================================
// MAIN LOOP
// ==========================================
void printMemoryUsage(const char* label, unsigned long freeBytes,
                      unsigned long totalBytes, unsigned long minimumFreeBytes,
                      unsigned long largestBlock) {
    if (totalBytes == 0) {
        Serial.printf("[%s] Unavailable\n", label);
        return;
    }
    constexpr unsigned long bytesPerKiB = 1024;
    Serial.printf("[%s] %lu / %lu KiB free (%lu%%) | Low since boot: %lu KiB | Largest free block: %lu KiB\n",
                  label, freeBytes / bytesPerKiB, totalBytes / bytesPerKiB,
                  freeBytes * 100 / totalBytes, minimumFreeBytes / bytesPerKiB,
                  largestBlock / bytesPerKiB);
}

void printFlashUsage() {
    constexpr unsigned long bytesPerKiB = 1024;
    Serial.printf("[Flash firmware]\n"
                  "  Installed image: %lu KiB\n"
                  "  Next OTA slot:   %lu KiB capacity\n"
                  "  Flash chip:      %lu KiB capacity\n\n",
                  static_cast<unsigned long>(ESP.getSketchSize()) / bytesPerKiB,
                  static_cast<unsigned long>(ESP.getFreeSketchSpace()) / bytesPerKiB,
                  static_cast<unsigned long>(ESP.getFlashChipSize()) / bytesPerKiB);

    Serial.println("[Flash radio filesystem]");
    if (!radioIconCacheReady) {
        Serial.println("  Unavailable\n");
        return;
    }
    const unsigned long used = LittleFS.usedBytes();
    const unsigned long total = LittleFS.totalBytes();
    Serial.printf("  Used: %lu / %lu KiB (%lu%%)\n"
                  "  Free: %lu KiB\n\n",
                  used / bytesPerKiB, total / bytesPerKiB,
                  total ? used * 100 / total : 0UL, (total - used) / bytesPerKiB);
}

void loop() {

    uint32_t now = millis();
    playbackState = audioPlaybackState();
    static bool firmwareModalVisible = false;
    static uint8_t lastFirmwareProgress = 101;
    const FirmwareUpdateSnapshot update = getFirmwareUpdateSnapshot();
    if (update.state == FirmwareUpdateState::Installing) {
        if (!firmwareModalVisible || update.progress != lastFirmwareProgress) {
            drawFirmwareUpdateProgress(update.progress, !firmwareModalVisible,
                                       lastFirmwareProgress);
            firmwareModalVisible = true;
            lastFirmwareProgress = update.progress;
        }
        radioWebServer.handleClient();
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

    // Touch: cycle through the available screens
    updateTouch();
    updateMenuMotion(now);

    // WiFi management
    updateWiFi();
    updateRadio();
    updateSdBrowser(now);
    updateAudioBufferBar(millis());
    updateMainTextMarquees(now);
    if (wifiDnsActive) {
        wifiDnsServer.processNextRequest();
    }
    radioWebServer.handleClient();
    if (webPlaybackStopPending) {
        webPlaybackStopPending = false;
        if (audioInitialized) stopPlayerAudio();
        portENTER_CRITICAL(&audioInfoMux);
        pendingStationNameUpdate = false;
        pendingStreamTitleUpdate = false;
        portEXIT_CRITICAL(&audioInfoMux);
        if (currentScreen == SCREEN_MAIN) drawMenuScreen();
        else if (currentScreen == SCREEN_SD_BROWSER) drawSdBrowserScreen();
    }
    refreshFirmwareUpdateDisplay();
    if (deviceHostnameRestartAt &&
        static_cast<int32_t>(millis() - deviceHostnameRestartAt) >= 0) {
        DIAGNOSTICS_LOG(Serial.println("[WiFi] Rebooting to apply the new hostname"));
        delay(100);
        ESP.restart();
    }

    // Display the local clock; synchronization runs independently.
    if (now - lastClockDraw >= 1000) {
        lastClockDraw = now;
        drawClock();
        if ((firmwareInitialCheckPending ||
             now - lastFirmwareUpdateCheck >= FIRMWARE_UPDATE_INTERVAL_MS) &&
            queueFirmwareUpdateCheck()) {
            DIAGNOSTICS_LOG(Serial.println("[OTA] Scheduled release check"));
        }
    }

    // System diagnostics
    if (serialDiagnosticsEnabled.load() && now - lastLog >= 10000) {

        lastLog = now;

        Serial.println();
        printNtpDiagnostics();
        Serial.println();
        Serial.printf(
            "[System] Uptime: %lu s\n\n",
            (unsigned long)(now / 1000)
        );
        printMemoryUsage("RAM", ESP.getFreeHeap(), ESP.getHeapSize(),
                         ESP.getMinFreeHeap(), ESP.getMaxAllocHeap());
        printMemoryUsage("PSRAM", ESP.getFreePsram(), ESP.getPsramSize(),
                         ESP.getMinFreePsram(), ESP.getMaxAllocPsram());
        Serial.println();
        printFlashUsage();

        if (sdPlaybackActive) {
            Serial.printf("[Audio SD] %lu Hz, input %lu/%lu KiB, DMA backlog recoveries %lu\n",
                          static_cast<unsigned long>(playbackState.sampleRate),
                          static_cast<unsigned long>(playbackState.bufferFilled / 1024),
                          static_cast<unsigned long>(playbackState.bufferCapacity / 1024),
                          static_cast<unsigned long>(playbackState.dmaBacklogRecoveries - sdDmaBacklogStart));
        }

        if (wifiConnected) {
            Serial.printf(
                "[WiFi] RSSI: %d dBm (%d/5)\n\n",
                WiFi.RSSI(),
                getWifiLevel(WiFi.RSSI())
            );
        }
    }

    delay(1);
}
