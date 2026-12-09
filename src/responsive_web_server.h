#pragma once

#include <WebServer.h>

// Drop idle clients promptly so the synchronous web server keeps servicing CAN.
class ResponsiveWebServer : public WebServer {
 public:
  explicit ResponsiveWebServer(int port) : WebServer(port) {}
  void handleClient() override {
    if (_currentStatus == HC_WAIT_READ && _currentClient.connected() &&
        !_currentClient.available() && uint32_t(millis() - _statusChange) > 1200) {
      _currentClient.stop();
    }
    WebServer::handleClient();
  }
};
