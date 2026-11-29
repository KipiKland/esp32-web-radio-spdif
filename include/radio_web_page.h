#pragma once

class WebServer;

enum class RadioWebPage {
    Player,
    Settings,
    SdBrowser,
    WiFiSetup
};

void sendRadioWebPage(WebServer& server, RadioWebPage page);
