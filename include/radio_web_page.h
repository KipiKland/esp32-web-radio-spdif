#pragma once

class WebServer;

enum class RadioWebPage {
    Player,
    Settings,
    WiFiSetup
};

void sendRadioWebPage(WebServer& server, RadioWebPage page);
