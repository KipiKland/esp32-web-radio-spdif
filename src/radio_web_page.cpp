#include "radio_web_page.h"
#include <WebServer.h>
#include <esp_heap_caps.h>
#include <memory>
#include <string_view>
#include <strings.h>

extern "C" {
#include <miniz.h>
}

namespace {
struct WebPage {
    const uint8_t* data;
    size_t gzipSize;
    size_t htmlSize;
};
#include "compressed_web_pages.h"

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

bool tokenEquals(std::string_view token, std::string_view expected) {
    return token.size() == expected.size() &&
           strncasecmp(token.data(), expected.data(), token.size()) == 0;
}

// HTTP weights have up to three decimal places. Use thousandths throughout.
int encodingWeight(std::string_view parameter) {
    const auto equals = parameter.find('=');
    if (equals == parameter.npos || !tokenEquals(trim(parameter.substr(0, equals)), "q")) return 0;
    const auto value = trim(parameter.substr(equals + 1));
    if (value.empty() || (value[0] != '0' && value[0] != '1')) return 0;
    int weight = (value[0] - '0') * 1000;
    if (value.size() == 1) return weight;
    if (value[1] != '.' || value.size() > 5) return 0;
    int place = 100;
    for (char c : value.substr(2)) {
        if (c < '0' || c > '9') return 0;
        weight += (c - '0') * place;
        place /= 10;
    }
    return weight <= 1000 ? weight : 0;
}

enum class Encoding { Identity, Gzip, Unacceptable };

Encoding selectEncoding(std::string_view header) {
    int gzip = -1, identity = -1, wildcard = -1;
    while (!header.empty()) {
        const auto comma = header.find(',');
        const auto item = trim(header.substr(0, comma));
        const auto semi = item.find(';');
        const auto name = trim(item.substr(0, semi));
        const int weight = semi == item.npos ? 1000 : encodingWeight(item.substr(semi + 1));
        if (tokenEquals(name, "gzip") || tokenEquals(name, "x-gzip")) gzip = weight;
        else if (tokenEquals(name, "identity")) identity = weight;
        else if (name == "*") wildcard = weight;
        if (comma == header.npos) break;
        header.remove_prefix(comma + 1);
    }
    if (gzip < 0) gzip = wildcard;
    if (gzip > 0 && gzip >= identity) return Encoding::Gzip;
    if (identity > 0 || (identity < 0 && wildcard != 0)) return Encoding::Identity;
    return Encoding::Unacceptable;
}

struct InflateBuffer {
    tinfl_decompressor decoder;
    uint8_t window[PAGE_WINDOW_SIZE];
};

void sendPlainHtml(WebServer& server, const WebPage& page) {
    std::unique_ptr<InflateBuffer, decltype(&free)> buffer(
        static_cast<InflateBuffer*>(heap_caps_malloc_prefer(sizeof(InflateBuffer), 2,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)), &free);
    if (!buffer) {
        server.send(503, "text/plain", "Insufficient memory to serve this page");
        return;
    }
    tinfl_init(&buffer->decoder);
    const uint8_t* input = page.data + 10;
    size_t remaining = page.gzipSize - 10 - 8;
    size_t sent = 0;
    server.setContentLength(page.htmlSize);
    server.send(200, "text/html", "");
    for (;;) {
        size_t consumed = remaining;
        size_t produced = sizeof(buffer->window);
        const auto status = tinfl_decompress(&buffer->decoder, input, &consumed,
            buffer->window, buffer->window, &produced, 0);
        if (status < 0 || produced > page.htmlSize - sent) break;
        if (produced) server.sendContent(reinterpret_cast<const char*>(buffer->window), produced);
        sent += produced;
        if (status == TINFL_STATUS_DONE && sent == page.htmlSize) return;
        if (status != TINFL_STATUS_HAS_MORE_OUTPUT || produced != sizeof(buffer->window)) break;
        input += consumed;
        remaining -= consumed;
    }
    server.client().stop();
}
} // namespace

void sendRadioWebPage(WebServer& server, RadioWebPage pageType) {
    const auto& page = pageType == RadioWebPage::WiFiSetup ? WIFI_SETUP_PAGE :
                       pageType == RadioWebPage::Settings ? RADIO_PAGE :
                       pageType == RadioWebPage::Diagnostics ? DIAGNOSTICS_PAGE :
                       PLAYER_PAGE;
    server.sendHeader("Cache-Control", "private, max-age=60");
    server.sendHeader("Vary", "Accept-Encoding");
    switch (selectEncoding(server.header("Accept-Encoding").c_str())) {
    case Encoding::Gzip:
        server.sendHeader("Content-Encoding", "gzip");
        server.send_P(200, "text/html", reinterpret_cast<const char*>(page.data), page.gzipSize);
        break;
    case Encoding::Identity:
        sendPlainHtml(server, page);
        break;
    case Encoding::Unacceptable:
        server.send(406, "text/plain", "");
        break;
    }
}
