#include <WiFi.h>
#include "responsive_web_server.h"
#include <SPI.h>
#include <mcp2515.h>
#include <driver/twai.h>
#include "ota_updater.h"
#include <Preferences.h>
#include "dnd_scroll_cycle.h"
#include "web_pages.h"

#include "credentials.h"  // Local credentials, excluded from Git
static const int TWAI_TX=15, TWAI_RX=16;
ResponsiveWebServer server(80);
struct BusStatus { 
  bool ready=false; 
  uint32_t last=0; 
  bool seen=false; 
};

BusStatus chassis;

static esp_err_t sendTwaiCanFrame(const twai_message_t* msg){
  return twai_transmit(msg, pdMS_TO_TICKS(100));
}

// ---- 打灯自动变道全局状态（声明需早于 status()）----
static const uint32_t UI_CHASSIS_ID = 0x293;
bool autoLcEnabled = false, autoLcNvsReady = false;

// The control dashboard is available on the device's Wi-Fi; OTA uses separate authentication.
String busStatus(const BusStatus& b) { 
  if(!b.ready)
    return "初始化失败"; 
  if(!b.seen || uint32_t(millis()-b.last)>5000)
    return "无近期数据"; 
  return "接收中"; 
}
void status(){
  server.sendHeader("Cache-Control","no-store");
  String s="{\"a\":\""+busStatus(chassis)+"\"";
  s+=",\"autoLcEnabled\":"+String(autoLcEnabled?"true":"false")+",\"autoLcNvsReady\":"+String(autoLcNvsReady?"true":"false");
  s+=",\"dndEnabled\":"+String("false")+",\"dndNvsReady\":"+String("false");
  s += "}";
  server.send(200,"application/json",s);
}

// from P4-CAN：观测 CAN A 上的 0x293，若 bit24..25（byte3 bit0..1）非 ON(1)，
// 则复制该帧、置 ON=1、计数器+1、重算 checksum 后经 CAN A 覆盖重发。开关默认关。
// 0x293 加和校验：高字节 + 低字节 + data[0..6]，取低 8 位
uint8_t ui293Checksum(const uint8_t* d){ 
  uint16_t s=(uint16_t)(UI_CHASSIS_ID>>8)+(uint16_t)(UI_CHASSIS_ID&0xFF); for(uint8_t i=0;i<7;i++) s+=d[i]; 
  return (uint8_t)s; 
}
// 将帧改为“自动变道使能=开”：byte3 bit0..1=01，byte6 高 4 位计数+1，byte7 重算校验
void applyAutoLaneChange(uint8_t* d){
  d[3] = (uint8_t)((d[3] & 0xFCu) | 0x01u);
  uint8_t cnt = (uint8_t)(((d[6] >> 4) + 1u) & 0x0Fu);
  d[6] = (uint8_t)((d[6] & 0x0Fu) | (uint8_t)(cnt << 4));
  d[7] = ui293Checksum(d);
}
// Each visible independent switch has its own persistent NVS key.
static bool saveFeatureFlag(const char* key, bool value){
  Preferences p;
  if(!p.begin("feature-ui",false)) return false;
  bool ok=p.putBool(key,value)==1; p.end(); return ok;
}
// /auto-lane-change 接口：enable=1 开启，enable=0 关闭
void autoLcHandler(){
  if(!server.hasArg("enable") || (server.arg("enable")!="0" && server.arg("enable")!="1")){
    server.send(400,"application/json","{\"ok\":false,\"error\":\"enable 必须为0或1\"}"); return;
  }
  bool want=server.arg("enable")=="1";
  if(!want) autoLcEnabled=false;
  if(!saveFeatureFlag("autolc",want)){
    autoLcNvsReady=false;
    server.send(500,"application/json","{\"ok\":false,\"error\":\"配置保存失败，请核对当前状态；重启后设置可能恢复\"}"); return;
  }
  autoLcEnabled=want; autoLcNvsReady=true;
  server.send(200,"application/json",String("{\"ok\":true,\"autoLcEnabled\":")+(autoLcEnabled?"true":"false")+"}");
}

// CAN B（TWAI）BUS_OFF 检测与恢复：进入 BUS_OFF 时启动恢复，恢复完成后重新启动驱动。
void canBRecoverTick(){
  if(!chassis.ready) return;
  static uint32_t lastRecoverMs = 0;
  twai_status_info_t st;
  if(twai_get_status_info(&st)!=ESP_OK) return;
  uint32_t now=millis();
  if(st.state==TWAI_STATE_BUS_OFF){
    if(uint32_t(now-lastRecoverMs)<1000) return; // 恢复限速，避免频繁重入
    lastRecoverMs=now;
    twai_initiate_recovery(); // 进入 RECOVERING，完成后转 STOPPED
  } else if(st.state==TWAI_STATE_STOPPED){
    if(uint32_t(now-lastRecoverMs)<1000) return;
    lastRecoverMs=now;
    twai_start(); // 重新启动，回到 RUNNING
  }
}
static void loadFeatureConfiguration(){
  Preferences p; 
  if(p.begin("feature-ui",false)){ 
    autoLcEnabled=p.getBool("autolc",false); 
    autoLcNvsReady=true; 
  } 
}

// 观测到 CAN A 的 0x293 帧时调用：更新状态并（若开启）覆盖重发
void autoLcOnFrame(twai_message_t& msg){
  if((msg.data[3] & 0x03u) == 0x01u) 
    return; // 已经是 ON，不必注入
  twai_message_t outMsg = msg; 
  applyAutoLaneChange(outMsg.data);
  if (sendTwaiCanFrame(&outMsg) != ESP_OK)
    Serial.println("Failed to send TWAI frame");
}

void ProcessChassisCan(){
  twai_message_t msg;
  if(!chassis.ready)
    return;
  for(int i=0;i<32 && twai_receive(&msg,0)==ESP_OK;i++){
    if(msg.identifier==UI_CHASSIS_ID && msg.data_length_code==8) {
      //log
      Serial.print("Received 0x293 frame: ");
      for(int i=0;i<msg.data_length_code;i++){
        Serial.print(msg.data[i], HEX);
        Serial.print(" ");
      }
      Serial.println();

      if (autoLcEnabled)
        autoLcOnFrame(msg);
    }
  }
}


void setup(){
  Serial.begin(115200);
  const unsigned long serialStart = millis();
  while (!Serial && millis() - serialStart < 3000) {
    delay(10);
  }
  Serial.println("Setup starting...");
  loadFeatureConfiguration(); 
  Serial.println("Feature configuration loaded.");

  
  Serial.println("Initializing CAN interface...");
// Official example uses the library default oscillator setting. Verify against your board.
  twai_general_config_t g=TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)TWAI_TX,(gpio_num_t)TWAI_RX,TWAI_MODE_NORMAL);
  g.tx_queue_len=8;
  g.rx_queue_len=64;
  twai_timing_config_t t=TWAI_TIMING_CONFIG_500KBITS();
  twai_filter_config_t f=TWAI_FILTER_CONFIG_ACCEPT_ALL();

  chassis.ready=(twai_driver_install(&g,&t,&f)==ESP_OK && twai_start()==ESP_OK);
  Serial.print("CAN interface initialized. Ready: ");
  Serial.println(chassis.ready);

  Serial.println("Initializing Wi-Fi AP...");
  WiFi.mode(WIFI_AP); 
  if(!WiFi.softAP(SSID, PASSWORD)) {
    Serial.println("Wi-Fi AP start failed");
  } else {
    Serial.println("Wi-Fi AP started successfully");
  }
  server.on("/",HTTP_GET,[]{server.sendHeader("Cache-Control","no-store"); server.send_P(200,"text/html; charset=utf-8",web_pages::dashboard);});
  server.on("/status",HTTP_GET,status);
  server.on("/auto-lane-change",HTTP_POST,autoLcHandler);
  //server.on("/dnd",HTTP_POST,dndHandler);
  
  server.begin();
  Serial.print("Wi-Fi AP IP address: ");
  Serial.println(WiFi.softAPIP());
}

void loop(){
  uint32_t webStart=millis(); 
  server.handleClient();
  uint32_t webMs=uint32_t(millis()-webStart);
  
  // CAN B 总线故障（BUS_OFF）检测与恢复；恢复后重新计入就绪
  canBRecoverTick();

  ProcessChassisCan();
  //log:
  // twai_message_t msg;
  // if(chassis.ready)
  //   for(int i=0;i<32 && twai_receive(&msg,0)==ESP_OK;i++){
  //     if(msg.identifier==0x293 && msg.data_length_code==8) {
  //       //log frame for debugging
  //       Serial.print("Received frame: ");
  //       for(int i=0;i<msg.data_length_code;i++){
  //         Serial.print(msg.data[i], HEX);
  //         Serial.print(" ");
  //       }
  //       Serial.println();
  //     }

  //     chassis.last=millis();
  //     chassis.seen=true;
  //   }
  delay(1);
}
