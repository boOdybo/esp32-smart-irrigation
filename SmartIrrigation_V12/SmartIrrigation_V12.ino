#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <math.h>
#include <stddef.h>

// ESP32 Dev Module / Arduino-ESP32. All web assets are embedded.
constexpr uint8_t SOIL_PIN=32, RELAY_PIN=14, TRIG_PIN=25, ECHO_PIN=26;
constexpr char AP_SSID[]="Smart-Irrigation";
constexpr char AP_PASS[]="CHANGE-THIS-DEMO-PASS";
constexpr uint32_t SAMPLE_MS=1000, LOG_N=120, CFG_MAGIC=0x49525231;
enum Mode : uint8_t { MODE_OFF, MODE_AUTO, MODE_MANUAL };
enum Reason : uint8_t { STARTUP, STATE_DISABLED, STATE_SENSOR, LOW_WATER, STATE_READY, WATERING,
                       SOAKING, MOIST, MANUAL_READY, CYCLE_LIMIT, STATE_STORAGE };
struct Config {
  uint32_t magic;
  float depth, gap, tankMin, tankResume, soilStart, soilStop;
  int dryRaw, wetRaw;
  uint32_t burstSec, soakSec, logMin, maxCycles;
  uint8_t mode, activeLow;
};
struct Record {
  uint32_t seq, boot, uptime;
  int16_t water10, soil10, height10, raw;
  uint8_t pump, reason;
};
Config cfg={CFG_MAGIC,100,5,15,25,30,55,3100,1300,10,120,5,3,MODE_OFF,1};
Preferences prefs;
WebServer server(80);
Record records[LOG_N]={};
uint32_t lastSeq=0, bootId=0;
bool storageOK=false, logOK=true, pumpOn=false, waterOK=false, demand=false;
bool tankValid=false, soilValid=false, manualRequest=false, locked=false;
uint8_t goodTank=0, goodSoil=0;
uint32_t lastSample=0, lastLog=0, started=0, stopped=0, cycles=0;
float tankPct=NAN, heightCm=NAN, distanceCm=NAN, soilPct=NAN;
int soilRaw=-1;
Reason reason=STARTUP;

bool validConfig(const Config &c);
bool saveConfig(const Config &next);
bool range(float x,float lo,float hi){return isfinite(x)&&x>=lo&&x<=hi;}
bool validConfig(const Config &c){
  return c.magic==CFG_MAGIC && range(c.depth,5,390) && range(c.gap,2,100)
    && c.depth+c.gap<=395 && range(c.tankMin,1,95)
    && range(c.tankResume,c.tankMin+1,100)
    && range(c.soilStart,0,95) && range(c.soilStop,c.soilStart+1,100)
    && c.dryRaw>=6 && c.dryRaw<=4089 && c.wetRaw>=6 && c.wetRaw<=4089
    && abs(c.dryRaw-c.wetRaw)>=100
    && c.burstSec>=1 && c.burstSec<=120 && c.soakSec>=10 && c.soakSec<=3600
    && c.logMin>=1 && c.logMin<=60 && c.maxCycles>=1 && c.maxCycles<=20
    && c.mode<=MODE_MANUAL && c.activeLow<=1;
}
uint8_t relayLevel(bool on){return (on==bool(cfg.activeLow))?LOW:HIGH;}
void setPump(bool on){
  gpio_set_level((gpio_num_t)RELAY_PIN,relayLevel(on));
  if(on!=pumpOn){
    pumpOn=on;
    if(on) started=millis(); else {stopped=millis();manualRequest=false;}
    Serial.printf("Pump %s\n",on?"ON":"OFF");
  }
}
void stopPump(){setPump(false);manualRequest=false;}
bool saveConfig(const Config &next){
  if(!storageOK||!validConfig(next))return false;
  if(prefs.putBytes("config",&next,sizeof(next))!=sizeof(next))return false;
  cfg=next; return true;
}
String keyFor(uint32_t slot){return "r"+String(slot);}
void loadMemory(){
  storageOK=prefs.begin("irrigation",false);
  if(!storageOK)return;
  Config stored;
  if(prefs.getBytesLength("config")==sizeof(stored) &&
     prefs.getBytes("config",&stored,sizeof(stored))==sizeof(stored)&&validConfig(stored))
    cfg=stored;
  for(uint32_t i=0;i<LOG_N;i++){
    String key=keyFor(i);
    Record r={};
    if(prefs.getBytesLength(key.c_str())==sizeof(r)&&
       prefs.getBytes(key.c_str(),&r,sizeof(r))==sizeof(r)&&r.seq>0&&r.seq%LOG_N==i){
      records[i]=r;
      if(r.seq>lastSeq)lastSeq=r.seq;
    }
  }
  bootId=prefs.getUInt("boot",0)+1;
  if(prefs.putUInt("boot",bootId)!=sizeof(bootId)) logOK=false;
}
int medianADC(){
  int a[9];
  for(int i=0;i<9;i++){a[i]=analogRead(SOIL_PIN);delayMicroseconds(400);}
  for(int i=1;i<9;i++){int v=a[i],j=i-1;while(j>=0&&a[j]>v){a[j+1]=a[j];j--;}a[j+1]=v;}
  return a[4];
}
float measureDistance(){
  digitalWrite(TRIG_PIN,LOW);delayMicroseconds(3);
  digitalWrite(TRIG_PIN,HIGH);delayMicroseconds(10);digitalWrite(TRIG_PIN,LOW);
  unsigned long t=pulseIn(ECHO_PIN,HIGH,30000);
  return t?t*0.0343f/2.0f:NAN;
}
void sampleSensors(){
  soilRaw=medianADC();
  bool sOK=soilRaw>5&&soilRaw<4090;
  if(sOK){
    float p=constrain(100.f*(soilRaw-cfg.dryRaw)/(cfg.wetRaw-cfg.dryRaw),0.f,100.f);
    soilPct=goodSoil?0.65f*soilPct+0.35f*p:p;
    if(goodSoil<3)goodSoil++;
  }else{goodSoil=0;soilPct=NAN;}
  soilValid=goodSoil>=3;
  distanceCm=measureDistance();
  // Reject missing echo and distance outside physically plausible geometry.
  bool tOK=range(distanceCm,2,400)&&distanceCm<=cfg.depth+cfg.gap+5;
  if(tOK){
    float h=constrain(cfg.depth+cfg.gap-distanceCm,0.f,cfg.depth);
    heightCm=goodTank?0.65f*heightCm+0.35f*h:h;
    tankPct=heightCm*100.f/cfg.depth;
    float immediate=h*100.f/cfg.depth;
    if(goodTank<3)goodTank++;
    // Immediate low-water cutoff; filtered measurement for recovery.
    if(immediate<=cfg.tankMin||tankPct<=cfg.tankMin)waterOK=false;
    else if(goodTank>=3&&immediate>=cfg.tankResume&&tankPct>=cfg.tankResume)waterOK=true;
  }else{goodTank=0;waterOK=false;heightCm=tankPct=NAN;}
  tankValid=goodTank>=3;
  if(!soilValid)demand=false;
  else if(soilPct>=cfg.soilStop){demand=false;cycles=0;locked=false;}
  else if(soilPct<=cfg.soilStart)demand=true;
}
bool elapsed(uint32_t now,uint32_t then,uint32_t ms){return uint32_t(now-then)>=ms;}
void control(){
  uint32_t now=millis();
  if(cfg.mode==MODE_MANUAL){
    setPump(manualRequest);
    reason=pumpOn?WATERING:MANUAL_READY;
    return;
  }
  if(!storageOK){stopPump();reason=STATE_STORAGE;return;}
  if(cfg.mode==MODE_OFF){stopPump();reason=STATE_DISABLED;return;}
  if(!tankValid||!soilValid){stopPump();reason=STATE_SENSOR;return;}
  if(!waterOK){stopPump();reason=LOW_WATER;return;}
  if(pumpOn){
    if(elapsed(now,started,cfg.burstSec*1000UL) || (cfg.mode==MODE_AUTO&&!demand)){
      stopPump();
      if(cfg.mode==MODE_AUTO&&demand&&cycles>=cfg.maxCycles)locked=true;
    }else{reason=WATERING;return;}
  }
  if(cfg.mode==MODE_AUTO&&locked){reason=CYCLE_LIMIT;return;}
  if(cfg.mode==MODE_AUTO&&!demand){reason=MOIST;return;}
  if(!elapsed(now,stopped,cfg.soakSec*1000UL)){reason=SOAKING;return;}
  {
    if(cycles>=cfg.maxCycles){locked=true;reason=CYCLE_LIMIT;return;}
    cycles++;
  }
  setPump(true);reason=WATERING;
}
int16_t scaled(float v){return isfinite(v)?int16_t(lroundf(v*10)):-1;}
void logSample(){
  if(!storageOK)return;
  Record r={lastSeq+1,bootId,millis()/1000,
    scaled(tankValid?tankPct:NAN),scaled(soilValid?soilPct:NAN),
    scaled(tankValid?heightCm:NAN),int16_t(soilRaw),uint8_t(pumpOn),uint8_t(reason)};
  uint32_t slot=r.seq%LOG_N;
  if(prefs.putBytes(keyFor(slot).c_str(),&r,sizeof(r))==sizeof(r)){
    records[slot]=r;lastSeq=r.seq;
  }else logOK=false;
}
String number(float x,int dp){return isfinite(x)?String(x,dp):String("null");}
String jsonBool(bool x){return x?"true":"false";}
String configJSON(){
  String j="{";
  j+="\"depth\":"+number(cfg.depth,1)+",\"gap\":"+number(cfg.gap,1);
  j+=",\"tankMin\":"+number(cfg.tankMin,1)+",\"tankResume\":"+number(cfg.tankResume,1);
  j+=",\"soilStart\":"+number(cfg.soilStart,1)+",\"soilStop\":"+number(cfg.soilStop,1);
  j+=",\"dryRaw\":"+String(cfg.dryRaw)+",\"wetRaw\":"+String(cfg.wetRaw);
  j+=",\"burstSec\":"+String(cfg.burstSec)+",\"soakSec\":"+String(cfg.soakSec);
  j+=",\"logMin\":"+String(cfg.logMin)+",\"maxCycles\":"+String(cfg.maxCycles);
  j+=",\"mode\":"+String(cfg.mode)+",\"activeLow\":"+String(cfg.activeLow)+"}";
  return j;
}
String statusJSON(){
  String j="{\"tank\":"+number(tankValid?tankPct:NAN,1);
  j+=",\"height\":"+number(tankValid?heightCm:NAN,1)+",\"distance\":"+number(distanceCm,1);
  j+=",\"soil\":"+number(soilValid?soilPct:NAN,1)+",\"raw\":"+String(soilRaw);
  j+=",\"pump\":"+jsonBool(pumpOn)+",\"waterOK\":"+jsonBool(waterOK);
  j+=",\"demand\":"+jsonBool(demand)+",\"locked\":"+jsonBool(locked);
  j+=",\"reason\":"+String(reason)+",\"cycles\":"+String(cycles);
  j+=",\"storage\":"+jsonBool(storageOK&&logOK)+",\"uptime\":"+String(millis()/1000);
  j+=",\"remaining\":"+String(pumpOn&&cfg.mode==MODE_AUTO?((elapsed(millis(),started,cfg.burstSec*1000UL))?0:(cfg.burstSec*1000UL-(millis()-started)+999)/1000):0);
  j+=",\"readyManual\":"+jsonBool(cfg.mode==MODE_MANUAL&&!pumpOn);
  j+=",\"config\":"+configJSON()+"}";
  return j;
}
void json(int code,const String& s){server.sendHeader("Cache-Control","no-store");server.send(code,"application/json; charset=utf-8",s);}
void error(int code,const char* msg){json(code,String("{\"error\":\"")+msg+"\"}");}
bool parse(const char* name,float &v){
  if(!server.hasArg(name))return false;
  String text=server.arg(name);char* end=nullptr;
  v=strtof(text.c_str(),&end);
  return end!=text.c_str()&&*end=='\0'&&isfinite(v);
}
bool integerField(const char* name,uint32_t &v){
  float f;if(!parse(name,f)||f<0||f>100000||floorf(f)!=f)return false;
  v=uint32_t(f);return true;
}
void handleConfig(){
  Config c=cfg;uint32_t dry,wet,mode,pol;
  if(!parse("depth",c.depth)||!parse("gap",c.gap)||!parse("tankMin",c.tankMin)||
     !parse("tankResume",c.tankResume)||!parse("soilStart",c.soilStart)||!parse("soilStop",c.soilStop)||
     !integerField("dryRaw",dry)||!integerField("wetRaw",wet)||dry>4095||wet>4095||
     !integerField("burstSec",c.burstSec)||!integerField("soakSec",c.soakSec)||
     !integerField("logMin",c.logMin)||!integerField("maxCycles",c.maxCycles)||
     !integerField("mode",mode)||mode>2||!integerField("activeLow",pol)||pol>1){
    error(400,"Invalid or missing field");return;
  }
  c.dryRaw=int(dry);c.wetRaw=int(wet);c.mode=uint8_t(mode);c.activeLow=uint8_t(pol);
  if(!validConfig(c)){error(400,"Settings out of range or inconsistent");return;}
  // Polarity changes always disarm the system; test with pump disconnected.
  if(c.activeLow!=cfg.activeLow)c.mode=MODE_OFF;
  stopPump();
  if(!saveConfig(c)){cfg.mode=MODE_OFF;error(500,"Flash write failed; irrigation disabled in RAM");return;}
  gpio_set_level((gpio_num_t)RELAY_PIN,relayLevel(false));
  // Re-evaluate calibration and interlocks before starting again.
  goodTank=goodSoil=0;tankValid=soilValid=waterOK=demand=false;
  soilPct=tankPct=heightCm=NAN;cycles=0;locked=false;
  stopped=millis();lastLog=millis();
  control();json(200,statusJSON());
}
void handleAction(){
  String a=server.arg("action");
  if(a=="stop"){
    stopPump();
    if(cfg.mode==MODE_MANUAL){control();json(200,statusJSON());return;}
    Config c=cfg;c.mode=MODE_OFF;
    if(!saveConfig(c)){
      // RAM fallback prevents re-start in this session.
      cfg.mode=MODE_OFF;error(500,"Stopped in RAM; flash write failed");return;
    }
  }else if(a=="start"){
    if(cfg.mode!=MODE_MANUAL){error(409,"Select manual mode first");return;}
    manualRequest=true;
  }else if(a=="auto"||a=="manual"||a=="off"){
    stopPump();
    Config c=cfg;c.mode=a=="auto"?MODE_AUTO:a=="manual"?MODE_MANUAL:MODE_OFF;
    if(!saveConfig(c)){cfg.mode=MODE_OFF;error(500,"Mode save failed");return;}
    stopped=millis();cycles=0;locked=false;
  }else if(a=="reset"){
    if(pumpOn){error(409,"Stop pump first");return;}
    locked=false;cycles=0;stopped=millis();
  }else{error(400,"Unknown action");return;}
  control();json(200,statusJSON());
}
String historyJSON(){
  String j="[";j.reserve(LOG_N*75);
  bool first=true;
  uint32_t begin=lastSeq>LOG_N?lastSeq-LOG_N+1:1;
  for(uint32_t s=begin;s<=lastSeq&&s>0;s++){
    Record &r=records[s%LOG_N];if(r.seq!=s)continue;
    if(!first)j+=",";
    first=false;
    j+="["+String(r.seq)+","+String(r.boot)+","+String(r.uptime)+",";
    j+=(r.water10<0?String("null"):String(r.water10/10.f,1));j+=",";
    j+=(r.soil10<0?String("null"):String(r.soil10/10.f,1));j+=",";
    j+=(r.height10<0?String("null"):String(r.height10/10.f,1));j+=",";
    j+=String(r.raw)+","+String(r.pump)+","+String(r.reason)+"]";
  }
  j+="]";return j;
}

const char PAGE[] PROGMEM=R"IRRHTML(
<!doctype html><html lang="ar" dir="rtl"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Smart Irrigation | نظام الري الذكي</title>
<style>
:root{--bg:#f2f5f1;--panel:#fff;--ink:#192c24;--muted:#62766a;--accent:#167a50;--line:#e1e8e0;--blue:#319ab0;--red:#b84640;--amber:#a76a13}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font:15px system-ui,Tahoma,Arial,sans-serif}main{max-width:1120px;margin:auto;padding:26px 20px 45px}header{display:flex;align-items:center;justify-content:space-between;gap:16px;margin-bottom:25px}h1,h2,h3,p{margin:0}h1{font-size:27px}h2{font-size:18px}h3{font-size:15px;color:var(--muted);font-weight:600}small,.muted{color:var(--muted);font-size:13px}.brand{display:flex;align-items:center;gap:13px}.logo{width:49px;height:49px;background:var(--accent);color:white;display:grid;place-items:center;border-radius:15px;font-size:25px}.badge{display:inline-flex;gap:7px;align-items:center;border-radius:30px;padding:8px 12px;background:#e1efe5;color:var(--accent);font-size:12px;font-weight:bold}.dot{background:currentColor;width:8px;height:8px;border-radius:50%}.offline{background:#fbe9e5;color:var(--red)}.notice{border-radius:13px;background:#e9eee7;padding:14px 18px;margin:0 0 18px;display:flex;align-items:center;justify-content:space-between;gap:12px}.notice.warn{background:#fff0df;color:#8d5512}.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:16px}.card{background:var(--panel);border:1px solid var(--line);border-radius:18px;padding:21px;box-shadow:0 4px 18px #19392b06;min-width:0}.measure{font-size:42px;font-weight:750;line-height:1.15;direction:ltr;display:inline-block;letter-spacing:-2px}.unit{font-size:19px;letter-spacing:0;color:var(--muted)}.metricTop{display:flex;align-items:center;justify-content:space-between;gap:10px}.gauge{height:128px;display:flex;align-items:center;gap:20px;margin:18px 0}.tank{position:relative;width:76px;height:119px;border:2px solid #bdd3db;border-radius:10px 10px 13px 13px;overflow:hidden;background:#eaf4f6;flex-shrink:0}.fill{position:absolute;bottom:0;width:100%;height:0;background:linear-gradient(180deg,#61c4d2,#238ca8);transition:height .4s}.tank:after{content:"";position:absolute;inset:0;background:repeating-linear-gradient(to top,transparent 0 22px,#ffffffa0 23px 24px);pointer-events:none}.ring{width:112px;height:112px;flex-shrink:0;border-radius:50%;display:grid;place-items:center;background:conic-gradient(var(--accent) 0%,#e5ede4 0%);transition:background .3s}.ringInside{width:90px;height:90px;border-radius:50%;background:white;display:grid;place-items:center;font-weight:700}.meter{height:8px;background:#e8eee7;border-radius:12px;overflow:hidden;margin-top:12px}.meter span{display:block;height:100%;width:0;background:var(--accent);transition:width .3s}.detail{display:flex;justify-content:space-between;border-top:1px solid var(--line);padding-top:13px;margin-top:12px;font-size:13px;color:var(--muted)}.pumpIcon{width:54px;height:54px;border-radius:15px;background:#eef3ed;display:grid;place-items:center;font-size:28px;color:var(--muted);margin:15px 0}.pumpIcon.on{background:#dff1e5;color:var(--accent)}.pumpState{font-size:28px;font-weight:750}.buttons{display:flex;flex-wrap:wrap;gap:8px;margin-top:15px}button{font:inherit;font-weight:650;border:0;padding:11px 15px;border-radius:10px;cursor:pointer;background:var(--accent);color:white}button.secondary{background:#e8eee7;color:var(--ink)}button.danger{background:#fbe9e5;color:var(--red)}button:disabled{opacity:.42;cursor:not-allowed}nav{display:flex;gap:6px;margin:24px 0 12px;padding:5px;background:#e5ebe3;border-radius:13px;width:max-content;max-width:100%}nav button{background:transparent;color:var(--muted);padding:10px 16px}nav button.active{background:white;color:var(--accent);box-shadow:0 2px 5px #0000000a}.section{display:none}.section.active{display:block}.formGrid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:15px}.group{border:1px solid var(--line);border-radius:14px;padding:17px}.group h3{margin-bottom:15px;color:var(--ink)}.fields{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:13px}label{display:flex;flex-direction:column;gap:7px;font-size:13px;color:var(--muted)}input,select{width:100%;border-radius:8px;border:1px solid #cddacb;background:#fbfcfb;color:var(--ink);padding:10px;font:inherit;outline-color:var(--accent)}input{direction:ltr;text-align:right}.fieldrow{display:flex;gap:5px}.fieldrow button{padding:5px 9px;font-size:11px;white-space:nowrap}.formFooter{display:flex;align-items:center;justify-content:space-between;gap:8px;margin-top:18px;flex-wrap:wrap}.chart{width:100%;height:230px;margin:18px 0 5px;display:block}.legend{display:flex;gap:19px;font-size:13px;color:var(--muted)}.legend span:before{content:"";display:inline-block;width:12px;height:3px;background:var(--accent);vertical-align:middle;margin-left:6px}.legend span:first-child:before{background:var(--blue)}.tablewrap{overflow:auto;max-height:345px;margin-top:12px}table{width:100%;border-collapse:collapse;white-space:nowrap;text-align:right;font-size:13px}th,td{padding:11px 10px;border-bottom:1px solid var(--line)}th{position:sticky;top:0;background:white;color:var(--muted);font-size:12px}footer{margin-top:22px;text-align:center;color:var(--muted);font-size:12px}.err{color:var(--red)}.ok{color:var(--accent)}@media(max-width:820px){.grid{grid-template-columns:repeat(2,minmax(0,1fr))}.grid .card:last-child{grid-column:span 2}.formGrid{grid-template-columns:1fr}}@media(max-width:520px){main{padding:18px 12px}h1{font-size:19px}.logo{width:38px;height:38px;font-size:20px}.grid{grid-template-columns:1fr}.grid .card:last-child{grid-column:auto}.card{padding:17px}.measure{font-size:35px}.notice{align-items:flex-start;flex-direction:column}.fields{gap:9px}nav button{padding:9px 12px}}
</style></head><body><main>
<header><div class="brand"><div class="logo">♧</div><div><h1>الري الذكي</h1><small>Smart Irrigation · ESP32</small></div></div><div class="badge offline" id="conn"><span class="dot"></span> جارٍ الاتصال</div></header>
<div class="notice" id="notice"><div><strong id="reason">جارٍ قراءة الحساسات...</strong><p class="muted" id="sub">النظام يعمل عبر الشبكة المحلية</p></div><span id="modeBadge" class="badge">—</span></div>
<div class="grid">
<div class="card"><div class="metricTop"><h3>مستوى الخزان</h3><span class="badge" id="waterBadge">—</span></div><div class="gauge"><div class="tank"><div class="fill" id="fill"></div></div><div><div class="measure" id="water">—</div><small>من سعة الارتفاع الكلي</small></div></div><div class="detail"><span>ارتفاع المياه</span><b id="height">—</b></div><div class="detail"><span>المسافة من الحساس</span><b id="distance">—</b></div></div>
<div class="card"><div class="metricTop"><h3>رطوبة التربة</h3><span class="badge" id="soilBadge">—</span></div><div class="gauge"><div class="ring" id="ring"><div class="ringInside" id="ringLabel">—</div></div><div><div class="measure" id="soil">—</div><small>رطوبة نسبية معايرة</small></div></div><div class="detail"><span>ADC الخام</span><b id="raw">—</b></div><div class="detail"><span>بداية الري / توقفه</span><b id="thresholds">—</b></div></div>
<div class="card"><h3>وحدة الري</h3><div class="buttons"><button class="secondary" onclick="action('auto')">تلقائي</button><button class="secondary" onclick="action('manual')">يدوي</button><button class="secondary" onclick="action('off')">تعطيل</button></div><p class="muted" id="manualWarning" hidden>تحذير: الوضع اليدوي يتجاوز جميع شروط الحساسات؛ راقب المياه بنفسك.</p><div class="pumpIcon" id="pumpIcon">↻</div><div class="pumpState" id="pump">—</div><p class="muted" id="pumpInfo">—</p><div class="buttons"><button id="start" disabled onclick="action('start')">Pump ON</button><button class="danger" onclick="action('stop')">Pump OFF</button><button class="secondary" id="reset" onclick="action('reset')">إعادة المحاولات</button></div><div class="detail"><span>المحاولات التلقائية</span><b id="cycles">—</b></div></div>
</div>
<nav><button class="active" data-tab="overview">السجل والاتجاهات</button><button data-tab="settings">الإعدادات والمعايرة</button></nav>
<section id="overview" class="section active"><div class="card"><div class="metricTop"><div><h2>سجل القياسات</h2><small>آخر 120 قياسًا محفوظًا في الذاكرة</small></div><button class="secondary" id="csv" onclick="exportCSV()">CSV ↓</button></div><canvas id="chart" class="chart"></canvas><div class="legend"><span>الخزان %</span><span>رطوبة التربة %</span></div><div class="tablewrap"><table><thead><tr><th>رقم</th><th>جلسة</th><th>زمن التشغيل</th><th>الخزان</th><th>التربة</th><th>الارتفاع</th><th>ADC</th><th>المضخة</th><th>الحالة</th></tr></thead><tbody id="logs"></tbody></table></div></div></section>
<section id="settings" class="section"><form class="card" id="form"><h2>إعدادات النظام</h2><p class="muted" style="margin:8px 0 18px">تُطبّق الإعدادات بعد الحفظ، مع إيقاف المضخة وإعادة التحقق من الحساسات.</p><div class="formGrid">
<div class="group"><h3>هندسة الخزان وحمايته</h3><div class="fields">
<label>ارتفاع الماء الأقصى (سم)<input type="number" name="depth" min="5" max="390" step=".1" required></label>
<label>فراغ الحساس عند الامتلاء (سم)<input type="number" name="gap" min="2" max="100" step=".1" required></label>
<label>حد منع الري (%)<input type="number" name="tankMin" min="1" max="95" step=".1" required></label>
<label>حد السماح مجددًا (%)<input type="number" name="tankResume" min="2" max="100" step=".1" required></label>
</div></div>
<div class="group"><h3>معايرة التربة وحدود الري</h3><div class="fields">
<label>ADC في التربة الجافة<div class="fieldrow"><input type="number" name="dryRaw" min="6" max="4089" required><button type="button" class="secondary" onclick="capture('dryRaw')">التقاط</button></div></label>
<label>ADC في التربة الرطبة<div class="fieldrow"><input type="number" name="wetRaw" min="6" max="4089" required><button type="button" class="secondary" onclick="capture('wetRaw')">التقاط</button></div></label>
<label>يبدأ الري تحت (%)<input type="number" name="soilStart" min="0" max="95" step=".1" required></label>
<label>يتوقف عند (%)<input type="number" name="soilStop" min="1" max="100" step=".1" required></label>
</div></div>
<div class="group"><h3>خوارزمية الري</h3><div class="fields">
<label>وضع التشغيل<select name="mode"><option value="0">متوقف</option><option value="1">تلقائي</option><option value="2">يدوي</option></select></label>
<label>نوع إشارة الريلاي<select name="activeLow"><option value="1">Active LOW</option><option value="0">Active HIGH</option></select></label>
<label>حد مدة النبضة (ثانية)<input type="number" name="burstSec" min="1" max="120" required></label>
<label>الانتظار للتشرب (ثانية)<input type="number" name="soakSec" min="10" max="3600" required></label>
<label>أقصى محاولات متتالية<input type="number" name="maxCycles" min="1" max="20" required></label>
</div><p class="muted" style="margin-top:12px">افصل المضخة كهربائيًا عند اختبار قطبية الريلاي؛ تغيير القطبية يعطّل الري.</p></div>
<div class="group"><h3>سجل البيانات</h3><div class="fields"><label>الفاصل بين القياسات (دقيقة)<input type="number" name="logMin" min="1" max="60" required></label></div><p class="muted" style="margin-top:12px">سجل دائري يحتفظ بآخر 120 قراءة. زمن كل قراءة محسوب منذ تشغيل جلستها، وليس تاريخًا حقيقيًا.</p><div class="detail"><span>حالة الذاكرة</span><b id="storage">—</b></div></div>
</div><div class="formFooter"><span id="msg" role="status" class="muted"></span><div class="buttons"><button type="button" class="secondary" onclick="loadForm()">تراجع عن التعديلات</button><button type="submit" id="save">حفظ وتطبيق</button></div></div></form></section>
<footer>ESP32 · Access Point محلي · لا يحتاج اتصالًا بالإنترنت</footer>
</main><script>
const $=id=>document.getElementById(id), form=$('form');
const reasons=['تهيئة النظام','الري معطّل','التحقق من الحساسات أو خطأ قراءة','الخزان منخفض / انتظار ارتفاعه','جاهز للري','عملية الري جارية','انتظار تشرب التربة','الرطوبة كافية / لا توجد حاجة للري','جاهز للتشغيل اليدوي','بلوغ الحد الأقصى للمحاولات','تعذر فتح الذاكرة'];
const modes=['متوقف','تلقائي','يدوي'];let state=null,rows=[],dirty=false,busy=false,revision=0;
const fmt=(v,s='')=>v==null?'—':Number(v).toFixed(1)+s;
const time=s=>Math.floor(s/3600)+':'+String(Math.floor(s/60)%60).padStart(2,'0')+':'+String(s%60).padStart(2,'0');
function put(id,v){$(id).textContent=v}
function loadForm(clear=true){if(!state)return;for(const [k,v] of Object.entries(state.config)){if(form.elements[k])form.elements[k].value=v}dirty=false;if(clear)put('msg','')}
function render(s){
  state=s;if(!dirty)loadForm(false);
  $('conn').className='badge';$('conn').innerHTML='<span class="dot"></span> متصل';
  put('reason',reasons[s.reason]||'—');put('modeBadge',modes[s.config.mode]);put('sub',s.storage?'التخزين المحلي متاح':'مشكلة في التخزين المحلي');
  $('notice').className='notice'+([2,3,9,10].includes(s.reason)||!s.storage?' warn':'');
  put('water',fmt(s.tank,'%'));put('height',fmt(s.height,' cm'));put('distance',fmt(s.distance,' cm'));
  $('fill').style.height=(s.tank??0)+'%';put('waterBadge',s.tank==null?'غير متاح':!s.waterOK?(s.config.mode===2?'مياه منخفضة / مراقبة فقط':'ري محظور'):s.tank>=95?'ممتلئ':'متاح للري');
  put('soil',fmt(s.soil,'%'));put('ringLabel',fmt(s.soil,'%'));put('raw',s.raw<0?'—':s.raw);
  $('ring').style.background='conic-gradient(var(--accent) '+(s.soil??0)+'%,#e5ede4 0%)';
  put('soilBadge',s.soil==null?'غير متاح':s.soil<=s.config.soilStart?'جافة':s.soil>=s.config.soilStop?'رطبة':'متوسطة');
  put('thresholds',s.config.soilStart+'% / '+s.config.soilStop+'%');
  $('pumpIcon').className='pumpIcon'+(s.pump?' on':'');put('pump',s.pump?'تعمل':'متوقفة');
  $('manualWarning').hidden=s.config.mode!==2;put('pumpInfo',s.config.mode===2?(s.pump?'تشغيل يدوي مستمر':'جاهز للتشغيل اليدوي'):(s.pump?'الحد المتبقي '+s.remaining+' ثانية':reasons[s.reason]));put('cycles',s.cycles+' / '+s.config.maxCycles);
  $('start').disabled=busy||!s.readyManual;$('reset').disabled=busy||s.pump;
  put('storage',s.storage?'متاحة':'خطأ');$('storage').className=s.storage?'ok':'err';
}
async function api(url,params){const r=await fetch(url,params?{method:'POST',body:new URLSearchParams(params)}:{cache:'no-store'});const data=await r.json();if(!r.ok)throw new Error(data.error||'Request failed');return data}
async function refresh(){if(busy)return;const rev=revision;try{const next=await api('/api/status');if(!busy&&rev===revision)render(next)}catch(e){$('conn').className='badge offline';$('conn').innerHTML='<span class="dot"></span> غير متصل';$('start').disabled=true;put('sub','آخر قراءات معروضة قديمة')}}
function capture(name){if(!state||state.raw<=5||state.raw>=4090){put('msg','القراءة الخام غير صالحة');return}form.elements[name].value=state.raw;dirty=true}
form.addEventListener('input',()=>{dirty=true;put('msg','تغييرات غير محفوظة')});
form.addEventListener('submit',async e=>{e.preventDefault();if(busy)return;
  const data=Object.fromEntries(new FormData(form));
  if(state&&Number(data.activeLow)!==state.config.activeLow&&!confirm('افصل المضخة كهربائياً قبل تغيير قطبية الريلاي. سيعود وضع التشغيل إلى متوقف. متابعة؟'))return;
  busy=true;revision++;$('save').disabled=true;try{const s=await api('/api/config',data);dirty=false;render(s);put('msg','تم حفظ الإعدادات في الذاكرة');}catch(e){put('msg','تعذر الحفظ: '+e.message)}finally{busy=false;$('save').disabled=false}});
async function action(a){if(busy)return;if(a==='start'&&!confirm('تشغيل مستمر دون حماية الحساسات. هل المياه متاحة؟'))return;
  busy=true;revision++;try{const s=await api('/api/action',{action:a});if(['stop','auto','manual','off'].includes(a))dirty=false;render(s)}catch(e){alert(e.message)}finally{busy=false;refresh()}}
document.querySelectorAll('nav button').forEach(b=>b.onclick=()=>{document.querySelectorAll('nav button').forEach(x=>x.classList.toggle('active',x===b));document.querySelectorAll('.section').forEach(x=>x.classList.toggle('active',x.id===b.dataset.tab));draw()});
function draw(){const c=$('chart');if(!c.clientWidth)return;const d=devicePixelRatio||1,W=c.clientWidth,H=230;c.width=W*d;c.height=H*d;const ctx=c.getContext('2d');ctx.scale(d,d);const L=40,R=15,T=12,B=24;ctx.font='11px system-ui';ctx.textAlign='right';for(let p=0;p<=100;p+=25){const y=T+(100-p)/100*(H-T-B);ctx.strokeStyle='#e1e8e0';ctx.beginPath();ctx.moveTo(L,y);ctx.lineTo(W-R,y);ctx.stroke();ctx.fillStyle='#62766a';ctx.fillText(p+'%',L-6,y+4)}
  for(const [idx,color] of [[3,'#319ab0'],[4,'#167a50']]){ctx.strokeStyle=color;ctx.lineWidth=2.4;ctx.beginPath();let prev=false;rows.forEach((r,i)=>{if(r[idx]==null){prev=false;return}if(i>0&&r[1]!==rows[i-1][1])prev=false;const x=L+(W-R-L)*i/Math.max(1,rows.length-1),y=T+(100-r[idx])/100*(H-T-B);if(prev)ctx.lineTo(x,y);else ctx.moveTo(x,y);prev=true});ctx.stroke();rows.forEach((r,i)=>{if(r[idx]==null)return;const x=L+(W-R-L)*i/Math.max(1,rows.length-1),y=T+(100-r[idx])/100*(H-T-B);ctx.fillStyle=color;ctx.beginPath();ctx.arc(x,y,2,0,Math.PI*2);ctx.fill()})}
  if(!rows.length){ctx.textAlign='center';ctx.fillStyle='#62766a';ctx.fillText('سيظهر السجل بعد حفظ أول قياس',W/2,H/2)}else{ctx.textAlign='left';ctx.fillText('#'+rows[0][0],L,H-5);ctx.textAlign='right';ctx.fillText('#'+rows[rows.length-1][0],W-R,H-5)}}
async function history(){try{rows=await api('/api/history');const body=$('logs');body.replaceChildren();[...rows].reverse().forEach(r=>{const tr=document.createElement('tr');[r[0],r[1],time(r[2]),fmt(r[3],'%'),fmt(r[4],'%'),fmt(r[5],' cm'),r[6],r[7]?'تعمل':'متوقفة',reasons[r[8]]||'—'].forEach(v=>{const td=document.createElement('td');td.textContent=v;tr.appendChild(td)});body.appendChild(tr)});draw()}catch(e){}}
function exportCSV(){const lines=['sequence,boot,uptime_seconds,tank_percent,soil_percent,height_cm,soil_adc,pump_on,reason_code',...rows.map(r=>r.join(','))];const url=URL.createObjectURL(new Blob([lines.join('\n')],{type:'text/csv'}));const a=document.createElement('a');a.href=url;a.download='irrigation-log.csv';a.click();setTimeout(()=>URL.revokeObjectURL(url),1000)}
window.addEventListener('resize',draw);refresh();history();setInterval(refresh,1500);setInterval(history,20000);
</script></body></html>
)IRRHTML";

void setup(){
  Serial.begin(115200);
  // Physical bias is needed to keep relay inactive during reset / boot.
  loadMemory();
  gpio_set_level((gpio_num_t)RELAY_PIN,relayLevel(false));
  gpio_set_direction((gpio_num_t)RELAY_PIN,GPIO_MODE_OUTPUT);
  gpio_set_level((gpio_num_t)RELAY_PIN,relayLevel(false));
  pinMode(TRIG_PIN,OUTPUT);digitalWrite(TRIG_PIN,LOW);pinMode(ECHO_PIN,INPUT);
  pinMode(SOIL_PIN,INPUT);analogReadResolution(12);analogSetPinAttenuation(SOIL_PIN,ADC_11db);
  stopped=millis();lastLog=millis();lastSample=millis()-SAMPLE_MS;
  WiFi.mode(WIFI_AP);
  if(!WiFi.softAP(AP_SSID,AP_PASS))Serial.println("AP failed");
  Serial.print("AP IP: ");Serial.println(WiFi.softAPIP());
  server.on("/",HTTP_GET,[]{server.send_P(200,"text/html; charset=utf-8",PAGE);});
  server.on("/api/status",HTTP_GET,[]{json(200,statusJSON());});
  server.on("/api/history",HTTP_GET,[]{json(200,historyJSON());});
  server.on("/api/config",HTTP_POST,handleConfig);
  server.on("/api/action",HTTP_POST,handleAction);
  server.onNotFound([]{error(404,"Not found");});
  server.begin();
}
void loop(){
  control();
  uint32_t now=millis();
  if(elapsed(now,lastSample,SAMPLE_MS)){lastSample=now;sampleSensors();control();}
  server.handleClient();
  control();
  now=millis();
  if(elapsed(now,lastLog,cfg.logMin*60000UL)){lastLog=now;logSample();}
  delay(2);
}
