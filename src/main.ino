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
static const int MCP_CS=10, MCP_RESET=9, SCK_PIN=12, MISO_PIN=13, MOSI_PIN=11;
static const int TWAI_TX=7, TWAI_RX=6;
MCP2515 mcp(MCP_CS, 10000000, &SPI);
ResponsiveWebServer server(80);
struct Bus { 
  bool ready=false; 
  uint32_t last=0; 
  bool seen=false; 
};
Bus chassis, vehicle;

static MCP2515::ERROR sendOtherA(const struct can_frame* f){ 
  return mcp.sendMessage(f); 
}

// ---- 打灯自动变道全局状态（声明需早于 status()）----
static const uint32_t UI_CHASSIS_ID = 0x293;
bool autoLcEnabled = false, autoLcNvsReady = false;
// ---- AP 免打扰（DND）：关座舱摄像头(0x3FD mux1 清 bit43) + 右滚轮加减消提示(0x3C2 mux1 data[3]) ----
// 开启后保留摄像头处理，并在新鲜中立模板可用时循环右滚轮 +1、0、-1、0。
// 步进 100ms，每组完成后等待 2 秒；手动滚轮操作时暂停。默认关。
bool dndEnabled = false, dndNvsReady = false;
bool dndCamActive = false;               // 是否已清过摄像头位（关闭时发一帧还原）
bool dndCamRestorePending = false;       // 关闭开关后：等待用新鲜模板发一帧还原 bit43
uint32_t dndCamOffMs = 0;                // 还原截止时刻（超过则放弃，避免无限等待）
uint8_t dndCamRaw43 = 0xFF;              // 最近观测 0x3FD mux1 byte5 bit3
// 0x3FD 摄像头模板
bool dndHasApTpl = false; uint8_t dndApTpl[8]; uint32_t dndApTplMs = 0;
// 滚轮循环在手动动作或缺少新鲜模板时暂停。
t2can::DndScrollCycle dndScrollCycle;
bool dndDiscardScrollBacklog = false;
bool otaFlushRx = false;
OtaUpdater ota(server, TOKEN);
// The control dashboard is available on the device's Wi-Fi; OTA uses separate authentication.
String busStatus(const Bus& b) { if(!b.ready)return "初始化失败"; if(!b.seen || uint32_t(millis()-b.last)>5000)return "无近期数据"; return "接收中"; }
void status(){
  server.sendHeader("Cache-Control","no-store");
  String s="{\"a\":\""+busStatus(chassis)+"\",\"b\":\""+busStatus(vehicle)+"\"";
  s+=",\"autoLcEnabled\":"+String(autoLcEnabled?"true":"false")+",\"autoLcNvsReady\":"+String(autoLcNvsReady?"true":"false");
  s+=",\"dndEnabled\":"+String(dndEnabled?"true":"false")+",\"dndNvsReady\":"+String(dndNvsReady?"true":"false");
  s += "}";
  server.send(200,"application/json",s);
}
// ---- 打灯自动变道（UI_autoLaneChangeEnable，chassis CAN 0x293 DLC8）----
// 移植自 P4-CAN：观测 CAN A 上的 0x293，若 bit24..25（byte3 bit0..1）非 ON(1)，
// 则复制该帧、置 ON=1、计数器+1、重算 checksum 后经 CAN A 覆盖重发。开关默认关。
// Tesla 0x293 加和校验：高字节 + 低字节 + data[0..6]，取低 8 位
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
// 观测到 CAN A 的 0x293 帧时调用：更新状态并（若开启）覆盖重发
void autoLcOnFrame(const struct can_frame& f){
  if(ota.inProgress()) 
    return;
  if(f.can_id != UI_CHASSIS_ID || f.can_dlc < 8) 
    return;
  if(!autoLcEnabled) 
    return;
  if((f.data[3] & 0x03u) == 0x01u) 
    return; // 已经是 ON，不必注入
  struct can_frame out = f; 
    applyAutoLaneChange(out.data);
  (void)sendOtherA(&out);
}
// ---- AP 免打扰 ----
void dndHandler(){
  if(!server.hasArg("enable") || (server.arg("enable")!="0" && server.arg("enable")!="1")){
    server.send(400,"application/json","{\"ok\":false,\"error\":\"enable 必须为0或1\"}"); return;
  }
  bool want=server.arg("enable")=="1";
  if(!want){
    // Stop the cycle immediately, even if persisting OFF subsequently fails.
    dndEnabled=false; dndScrollCycle.setEnabled(false);
    if(dndCamActive && !dndCamRestorePending){ dndCamRestorePending=true; dndCamOffMs=millis(); }
  }
  if(!saveFeatureFlag("dnd",want)){
    dndNvsReady=false;
    server.send(500,"application/json","{\"ok\":false,\"error\":\"配置保存失败，请核对当前状态；重启后设置可能恢复\"}"); return;
  }
  if(want){ dndEnabled=true; dndScrollCycle.setEnabled(true); dndCamRestorePending=false; }
  dndNvsReady=true;
  server.send(200,"application/json",String("{\"ok\":true,\"dndEnabled\":")+(dndEnabled?"true":"false")+"}");
}
// 观测 CAN A(Chassis) 的 0x3FD mux1 与 0x3C2 mux1 模板。
void dndObserve(const struct can_frame& f){
  if(f.can_id & (CAN_EFF_FLAG | CAN_RTR_FLAG | CAN_ERR_FLAG)) return;
  uint32_t id = f.can_id & 0x7FFu;
  if(id==0x3FD && f.can_dlc>=8 && (f.data[0]&0x07)==1){ memcpy(dndApTpl,f.data,8); dndHasApTpl=true; dndApTplMs=millis(); dndCamRaw43=(f.data[5]&0x08)?1:0; }
  else if(id==0x3C2){
    if(dndDiscardScrollBacklog) return;
    uint32_t now=millis();
    dndScrollCycle.observeFrame(now,id,false,f.can_dlc,f.data);
  }
}
static t2can::DndScrollCycle::SendResult dndSendScroll(void*, const uint8_t data[8]){
  // Drain received traffic before sending; do not queue behind pending TX.
  if(dndDiscardScrollBacklog || (mcp.getStatus() & 0x57)) return t2can::DndScrollCycle::SendResult::Busy;
  struct can_frame out{}; out.can_id=0x3C2; out.can_dlc=8; memcpy(out.data,data,8);
  MCP2515::ERROR result=sendOtherA(&out);
  if(result==MCP2515::ERROR_OK) return t2can::DndScrollCycle::SendResult::Submitted;
  if(result==MCP2515::ERROR_ALLTXBUSY) return t2can::DndScrollCycle::SendResult::Busy;
  // The library may have set TXREQ even when it reports an error.
  return t2can::DndScrollCycle::SendResult::Indeterminate;
}
// 主循环调用：清摄像头位 + 滚轮循环（均在 CAN A/Chassis）
void dndTick(){
  if(ota.inProgress() || !chassis.ready){ dndScrollCycle.setEnabled(false); return; }
  dndScrollCycle.setEnabled(dndEnabled);
  uint32_t now=millis();
  // 0) 关闭后的摄像头位还原：用新鲜 0x3FD mux1 模板把 bit43 置回 1 重发一次。
  if(!dndEnabled && dndCamRestorePending){
    if(dndHasApTpl && (now-dndApTplMs)<30000UL && (now-dndCamOffMs)<30000UL){
      struct can_frame out; out.can_id=0x3FD; out.can_dlc=8; memcpy(out.data,dndApTpl,8);
      out.data[5]=(uint8_t)(out.data[5] | 0x08U); // 置 bit43 UI_enableCabinCamera=1 还原
      if(sendOtherA(&out)==MCP2515::ERROR_OK){ dndCamActive=false; dndCamRestorePending=false; }
    } else if((now-dndCamOffMs)>=30000UL){
      dndCamRestorePending=false; dndCamActive=false;
    }
    return;
  }
  if(!dndEnabled) return;
  // 1) 关摄像头：以最近 0x3FD mux1 模板清 bit43 重发（模板 30s 内有效）
  if(dndHasApTpl && (now-dndApTplMs)<30000UL){
    static uint32_t lastCamMs=0;
    if(dndCamRaw43==1 || !dndCamActive){
      if(now-lastCamMs>=500){
        lastCamMs=now;
        struct can_frame out; out.can_id=0x3FD; out.can_dlc=8; memcpy(out.data,dndApTpl,8);
        out.data[5]=(uint8_t)(out.data[5] & ~0x08U); // 清 bit43 UI_enableCabinCamera
        if(sendOtherA(&out)==MCP2515::ERROR_OK) dndCamActive=true;
      }
    }
  }
  // 2) 右滚轮 +1、0、-1、0，组内 100ms，组间 2 秒。
  dndScrollCycle.service(now,dndSendScroll,nullptr);
}
// CAN B（TWAI）BUS_OFF 检测与恢复：进入 BUS_OFF 时启动恢复，恢复完成后重新启动驱动。
void canBRecoverTick(){
  if(!vehicle.ready) return;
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
  { Preferences p; if(p.begin("feature-ui",false)){ autoLcEnabled=p.getBool("autolc",false); dndEnabled=p.getBool("dnd",false); autoLcNvsReady=true; dndNvsReady=true; p.end(); } }
}
// Drain the MCP2515 both before and after synchronous web processing.
void pollChassis(){
  struct can_frame frame;
  if(!chassis.ready) 
    return;
  for(int i=0;i<32 && mcp.readMessage(&frame)==MCP2515::ERROR_OK;i++){
    chassis.last=millis(); chassis.seen=true;
    if(frame.can_id==0x293 && frame.can_dlc==8) 
      autoLcOnFrame(frame);
    dndObserve(frame);
  }
  if(dndDiscardScrollBacklog && !mcp.checkReceive()){
    dndDiscardScrollBacklog=false;
    dndScrollCycle.requireQuietAfterBacklog(millis());
  }
}


void setup(){
  Serial.begin(115200); 
  loadFeatureConfiguration(); 
  pinMode(MCP_RESET,OUTPUT);
  digitalWrite(MCP_RESET,LOW);
  delay(10);
  digitalWrite(MCP_RESET,HIGH);
  delay(20);
  SPI.begin(SCK_PIN,MISO_PIN,MOSI_PIN,MCP_CS);

// Official example uses the library default oscillator setting. Verify against your board.
  chassis.ready=(
    mcp.reset()==MCP2515::ERROR_OK && 
    mcp.setBitrate(CAN_500KBPS)==MCP2515::ERROR_OK && 
    mcp.setNormalMode()==MCP2515::ERROR_OK
  );

  twai_general_config_t g=TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)TWAI_TX,(gpio_num_t)TWAI_RX,TWAI_MODE_NORMAL);
  g.tx_queue_len=8;
  g.rx_queue_len=64;
  twai_timing_config_t t=TWAI_TIMING_CONFIG_500KBITS();
  twai_filter_config_t f=TWAI_FILTER_CONFIG_ACCEPT_ALL();

  vehicle.ready=(twai_driver_install(&g,&t,&f)==ESP_OK && twai_start()==ESP_OK);

  WiFi.mode(WIFI_AP); 
  if(!WiFi.softAP(SSID,PASSWORD)) {
    Serial.println("AP start failed");
  }
  server.on("/",HTTP_GET,[]{server.sendHeader("Cache-Control","no-store"); server.send_P(200,"text/html; charset=utf-8",web_pages::dashboard);});
  server.on("/status",HTTP_GET,status);
  server.on("/auto-lane-change",HTTP_POST,autoLcHandler);
  server.on("/dnd",HTTP_POST,dndHandler);
  ota.registerRoutes([]() {
    otaFlushRx = true;
    dndScrollCycle.setEnabled(false);
    dndScrollCycle.invalidateTemplate();
    dndDiscardScrollBacklog = true;
  });
  server.begin();
  Serial.println(WiFi.softAPIP());
}

void loop(){
  if(!ota.inProgress() && !otaFlushRx && !ota.restartPending()) 
    pollChassis();
  uint32_t webStart=millis(); 
  server.handleClient();
  uint32_t webMs=uint32_t(millis()-webStart);
  if(webMs>=t2can::DndScrollCycle::kTemplateMaxAgeMs){ 
    dndScrollCycle.invalidateTemplateAt(millis()); 
    dndDiscardScrollBacklog=true; 
  }
  if(ota.restartPending()){ 
    ota.restart();
    return; 
  }
  // CAN B 总线故障（BUS_OFF）检测与恢复；恢复后重新计入就绪
  canBRecoverTick();
  // OTA 上传期间：完全暂停全部 CAN 发送，只保留网页/接收推进
  if(ota.inProgress()){ 
    delay(1); 
    return; 
  }
  if(otaFlushRx){
    struct can_frame stale; 
    for(int i=0;i<32 && mcp.readMessage(&stale)==MCP2515::ERROR_OK;i++){}
    twai_clear_receive_queue(); 
    otaFlushRx=false;
  }

  // OTA 成功在网页处理后立即重启，避免再运行发送任务。
  pollChassis();
  // Read recent manual input before scheduling the next automatic pulse.
  dndTick();
  twai_message_t msg;
  if(vehicle.ready)
    for(int i=0;i<32 && twai_receive(&msg,0)==ESP_OK;i++){
      vehicle.last=millis();
      vehicle.seen=true;
    }
  delay(1);
}
