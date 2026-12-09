#pragma once

#include <WebServer.h>

class OtaUpdater {
public:
  OtaUpdater(WebServer& server, const char* password)
      : server_(server), password_(password) {}

  void registerRoutes(void (*onStart)());
  bool inProgress() const { return inProgress_; }
  bool restartPending() const { return restartPending_; }
  void restart();

private:
  void servePage();
  void handleUpload(void (*onStart)());
  void finishUpload();
  void resetRequest();
  void failRequest(int code);

  WebServer& server_;
  const char* password_;
  bool fileSeen_ = false;
  bool updateStarted_ = false;
  bool fileEnded_ = false;
  bool inProgress_ = false;
  bool restartPending_ = false;
  size_t bytesWritten_ = 0;
  int httpError_ = 0;
};
