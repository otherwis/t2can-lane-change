#include "ota_updater.h"
#include "web_pages.h"
#include <Update.h>

void OtaUpdater::registerRoutes(void (*onStart)()) {
  server_.on("/update", HTTP_GET, [this]() { servePage(); });
  server_.on("/update", HTTP_POST, [this]() { finishUpload(); },
             [this, onStart]() { handleUpload(onStart); });
}

void OtaUpdater::restart() {
  delay(800);
  ESP.restart();
}

void OtaUpdater::resetRequest(){
  if(updateStarted_) Update.abort();
  fileSeen_ = false; updateStarted_ = false; fileEnded_ = false;
  bytesWritten_ = 0; httpError_ = 0; restartPending_ = false;
  inProgress_ = false;
}
void OtaUpdater::failRequest(int code){
  if(!httpError_) httpError_ = code;
  if(updateStarted_) Update.abort();
  updateStarted_ = false; fileEnded_ = false; restartPending_ = false;
}
void OtaUpdater::handleUpload(void (*onStart)()){
  HTTPUpload& up = server_.upload();
  if(up.status==UPLOAD_FILE_ABORTED){
    resetRequest(); Serial.println("# ota aborted");
    return;
  }
  if(!server_.authenticate("admin", password_)) return;
  if(up.status==UPLOAD_FILE_START){
    if(fileSeen_){ failRequest(400); return; } // 一个 POST 只接受一个文件
    resetRequest();
    fileSeen_ = true;
    inProgress_ = true;
    onStart();
    Serial.printf("# ota start %s\n", up.filename.c_str());
    if(!Update.begin(UPDATE_SIZE_UNKNOWN)){
      Update.printError(Serial); Update.abort(); failRequest(500);
    } else updateStarted_ = true;
  } else if(up.status==UPLOAD_FILE_WRITE){
    if(httpError_) return;
    if(!updateStarted_ || fileEnded_){ failRequest(400); return; }
    if(Update.write(up.buf, up.currentSize)!=up.currentSize){
      Update.printError(Serial); failRequest(500);
    } else bytesWritten_ += up.currentSize;
  } else if(up.status==UPLOAD_FILE_END){
    if(httpError_) return;
    if(!updateStarted_ || fileEnded_ || bytesWritten_==0 || bytesWritten_!=up.totalSize){
      failRequest(400); return;
    }
    fileEnded_ = true; // 延迟 Update.end，避免后续文件使已提交固件的请求失败
  }
}
void OtaUpdater::finishUpload(){
  if(!server_.authenticate("admin", password_)){
    resetRequest(); server_.requestAuthentication(); return; // 明确返回 401
  }
  int code = httpError_;
  if(!code && (!fileSeen_ || !updateStarted_ || !fileEnded_ || bytesWritten_==0)) code = 400;
  if(!code){
    if(Update.end(true)){
      updateStarted_ = false;
      Serial.printf("# ota success %u\n", (unsigned)bytesWritten_);
    } else {
      Update.printError(Serial); code = 500;
    }
  }
  bool ok = code==0;
  resetRequest(); // 包括失败的 Update 会话；空 POST 不继承上次成功状态
  server_.sendHeader("Connection","close");
  server_.send_P(ok ? 200 : code,"text/html; charset=utf-8",
    ok ? web_pages::otaSuccess : web_pages::otaFailure);
  restartPending_ = ok;
}
void OtaUpdater::servePage(){
  if (!server_.authenticate("admin", password_)) {
    server_.requestAuthentication();
    return;
  }
  server_.send_P(200,"text/html; charset=utf-8",web_pages::otaUpload);
}
