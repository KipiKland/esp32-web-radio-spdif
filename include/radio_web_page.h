#pragma once

class WebServer;

enum class RadioWebPage {
    Diagnostics,
    Player,
    Settings,
    WiFiSetup
};

void sendRadioWebPage(WebServer& server, RadioWebPage page);
