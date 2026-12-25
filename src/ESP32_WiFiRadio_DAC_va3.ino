// ESP32 内蔵DAC (GPIO25=L / GPIO26=R) WiFiネットラジオ デモ 
// ESP32_WiFiRadio_DAC_va3-12-22-L
// va3 (2026-12-16): 実機で GAIN 1.0 にすると変換ノイズ（ザラザラ）が消えた。
//   1) 初期 gain 0.30 -> 1.00（DACのコード幅を広く使う状態で起動）
//   2) 'd' キーで誤差フィードバック（1次ノイズシェーピング）を ON/OFF。
//      既定は OFF = va2 と同じ切り捨て変換のまま（実証済みの経路は不変）。
//      音量を下げる（gainを下げる）とザラザラが戻るはずなので、
//      同じ gain（例 0.30）で d の ON/OFF を比べるのが切り分け。
//      ON では 16bit->8bit の丸め誤差を次サンプルへ回し、
//      量子化ノイズを高域側へ寄せる。L/R ごとに誤差を保持する。
//   ※実機確認済み（2026-12-23）。SSID/PASSWORD は自分の値を入れること。
// va (LCD+SD移植版) で DAC DMA確保に失敗した件のメモリ切り分け版。
// 変更はメモリ周りだけ:
//   1) ストリームバッファ 64KB -> 32KB
//   2) DAC DMA desc_num 8->4 / buf_size 2048->1024 (16KB -> 4KB)
//   3) sprite は pushSprite 後に deleteSprite() で解放 (50x50x2=5KB)
//   4) setup/startStation の各段で freeHeap / maxAllocHeap を表示
// 合計で約49KB浮く計算。LCD・SD・WiFi・選局の動きは va のまま。
// ※実機確認済み（2026-12-23）。SSID/PASSWORD は自分の値を入れること。
//
// v5の変更は1点だけ（切り分け用）:
//   ストリーム用バッファ 16KB -> 64KB。
//   128kbps換算で約1秒分 -> 約4秒分。パケット遅延でバッファが空になると、
//   dac_continuous は無音ではなく「最後の電圧を保持」するので、
//   復帰した瞬間に段差ができてクリック／ノイズっぽく聞こえる。
//   これでノイズが減れば原因はバッファ枯渇。変わらなければ、
//   8bit量子化・WiFi電源変動・アナログ側を次に疑う。
//   ※局の切り替え時はバッファが溜まるまで数秒かかることがある。
//
//
// 現在の ESP8266Audio (IDF 5.x対応版) の AudioOutputI2S は、
// コンストラクタで output_mode を (void)output_mode; と捨てていて、
// INTERNAL_DAC 指定が効かない。結果、GPIO25=WCLK / GPIO26=BCLK の
// デジタルI2Sクロックがそのままアンプへ入っていた（クリック音の正体）。
// READMEの「INTERNAL_DACで内蔵DAC」表記は旧版の名残。
//
//
// AudioOutput を継承した自前の出力クラスで、IDF5 の
// dac_continuous (DMA) を直接叩いて GPIO25/26 の内蔵DACを鳴らす。
// ライブラリ: ESP8266Audio（最新版）/ ESP32 Arduinoコア 3.x 系のまま。
// ※音程が半分／倍に聞こえたら DAC_FREQ_FACTOR を切り替える。

//ストリーミング用 ヘッダをincludeします。
#include <WiFi.h>
#include <Preferences.h>
#include "AudioFileSourceICYStream.h"
#include "AudioFileSourceBuffer.h"
#include "AudioGeneratorMP3.h"
#include "AudioOutput.h"
#include "driver/dac_continuous.h"

//SDC ヘッダをincludeします。
#include "FS.h"
#include "SD.h"
#include "SPI.h"

//SDC がつかうGPIO
#define SDCS 5
#define SDC_MISO 19
#define SDC_MOSI 23
#define SDC_SCLK 18
//initialized pointers to SDC VSPI objects
SPIClass *vspi = NULL;  // SDC Use VSPI Setup Cler

#define gpio_put digitalWrite
#define gpio_get digitalRead
#define MHZ 1000000
#include "./LGFX_ESP32_TFT_LCD.hpp"  // ESP32+TFT_LCD 用に試験作成。またはユーザ自身が用意したLGFXクラスを準備します
#include <LovyanGFX.hpp>
// 準備したクラスのインスタンスを作成します。
static LGFX lcd;
static Preferences prefs;                  // LGFXのインスタンスを作成。
static LGFX_Sprite sprite(&lcd);  // スプライトを使う場合はLGFX_Spriteのインスタンスを作成。

volatile int32_t Tx, Ty; //touch Panell Buff
volatile uint8_t Tmr = 0; //touch Panell Buff

volatile bool snowDue = false; //Snow Flag

// ★ここだけ自分の環境に書き換える（チャットには書かない）
const char *SSID = "YOUR_SSID";  // va2: zip共有用に伏せた。自分の値を入れる
const char *PASSWORD = "YOUR_PASSWORD";


const char Ch_n[4][4] = {"CH1", "CH2", "CH3", "CH4"};

#define BOX_WID 60
#define BOX_PIC 5
#define BOX_LO1 260 //260 H

// ---- 雪（クリスマスVERの演出、16粒）----
#define SNOW_N 16
#define SNOW_X0 5
#define SNOW_Y0 5  // 12-21-C: XMAS1 spriteはpushSprite(5,5)
#define SNOW_W 230
#define SNOW_H 230 // 12-21-C
struct Flake { int16_t x, y; uint8_t spd; uint16_t bg[4]; bool drawn; }; //!!
static Flake flakes[SNOW_N];

// 12-21-B: lcd.readPixel()は実機で0だったので、spriteから色見本を拾う。
// 色は16bit RGB565のままuint16_tで保持する (uint32_tだとRGB888解釈で青に化ける)。
#define BG_STEP 4  // 12-21-I: 横帯化でheapが空いたので色見本を細かく戻す
#define BG_NX   58   // 230/4
#define BG_NY   58   // 230/4
static uint16_t bgGrid[BG_NY][BG_NX];
static bool bgReady = false;

static void bgCapture() {  // Dsp_ini内、deleteSprite()の前に呼ぶ
  for (int gy = 0; gy < BG_NY; gy++)
    for (int gx = 0; gx < BG_NX; gx++) {
      int x = gx * BG_STEP + 2; if (x > 229) x = 229;
      int y = gy * BG_STEP + 2; if (y > 229) y = 229;
      bgGrid[gy][gx] = sprite.readPixel(x, y);
    }
  bgReady = true;
}
static void bgCaptureBand(int bandY, int bandH) {
  for (int gy = 0; gy < BG_NY; gy++) {
    int y = gy * BG_STEP + 2; if (y > 229) y = 229;
    if (y < bandY || y >= bandY + bandH) continue;
    for (int gx = 0; gx < BG_NX; gx++) {
      int x = gx * BG_STEP + 2; if (x > 229) x = 229;
      bgGrid[gy][gx] = sprite.readPixel(x, y - bandY);
    }
  }
  bgReady = true;
}
static uint16_t bgColorAt(int lcdX, int lcdY) {  // pushSprite(5,5)前提
  int gx = (lcdX - 5) / BG_STEP;
  int gy = (lcdY - 5) / BG_STEP;
  if (gx < 0) gx = 0; if (gx >= BG_NX) gx = BG_NX - 1;
  if (gy < 0) gy = 0; if (gy >= BG_NY) gy = BG_NY - 1;
  return bgReady ? bgGrid[gy][gx] : (uint16_t)TFT_BLACK;
}
static uint32_t snowLast = 0;
static bool snowInit = false;

static void flakeSave(Flake &f) {
  f.bg[0] = bgColorAt(f.x,     f.y);
  f.bg[1] = bgColorAt(f.x + 1, f.y);
  f.bg[2] = bgColorAt(f.x,     f.y + 1);
  f.bg[3] = bgColorAt(f.x + 1, f.y + 1);
}
static void flakeErase(Flake &f) {
  if (!f.drawn) return;
  lcd.drawPixel(f.x,     f.y,     f.bg[0]);
  lcd.drawPixel(f.x + 1, f.y,     f.bg[1]);
  lcd.drawPixel(f.x,     f.y + 1, f.bg[2]);
  lcd.drawPixel(f.x + 1, f.y + 1, f.bg[3]);
  f.drawn = false;
}
void snowTick() {
  uint32_t now = millis();
  if (now - snowLast < 100) return;   // 100msに1回だけ
  snowLast = now;
  if (!snowInit) {
    snowInit = true;
    for (auto &f : flakes) {
      f.x = SNOW_X0 + random(SNOW_W - 2);
      f.y = SNOW_Y0 + random(SNOW_H - 2);
      f.spd = 1 + random(2);          // 1$301C2ドット/回
      f.drawn = false;
    }
  }
  for (auto &f : flakes) {
    flakeErase(f);                    // 元の絵の色に戻す
    f.y += f.spd;
    if (random(4) == 0) f.x += random(3) - 1;  // たまに横へゆらぐ
    if (f.y > SNOW_Y0 + SNOW_H - 3) { // 下まで落ちたら上へ戻る
      f.y = SNOW_Y0;
      f.x = SNOW_X0 + random(SNOW_W - 2);
    }
    if (f.x < SNOW_X0) f.x = SNOW_X0;
    if (f.x > SNOW_X0 + SNOW_W - 3) f.x = SNOW_X0 + SNOW_W - 3;
    flakeSave(f);                     // 描く前に元の色を覚える
    lcd.fillRect(f.x, f.y, 2, 2, TFT_WHITE);
    f.drawn = true;
  }
}


// ALTERモード（L/R交互）での変換周波数の倍率。まず1で試す。
#define DAC_FREQ_FACTOR 1

volatile char pendingCmd = 0;
// ---- 内蔵DAC出力クラス（GPIO25=L / GPIO26=R、8bit）----
class AudioOutputInternalDAC : public AudioOutput {
public:
  AudioOutputInternalDAC() {
    hertz = 44100;
    channels = 2;
    SetGain(1.00f);  // va3: GAIN 1.0 で変換ノイズが消えた実機結果に合わせた
  }
  ~AudioOutputInternalDAC() override {
    stop();
  }

  bool begin() override {
    if (handle) return true;
    dac_continuous_config_t cfg = {};
    cfg.chan_mask = DAC_CHANNEL_MASK_ALL;  // ch0=GPIO25, ch1=GPIO26
    cfg.desc_num = 4;  // va2: 8->4
    cfg.buf_size = 1024;  // va2: 2048->1024
    cfg.freq_hz = (uint32_t)hertz * DAC_FREQ_FACTOR;
    cfg.offset = 0;
    cfg.clk_src = DAC_DIGI_CLK_SRC_APLL;     // 44.1kHz系を正確に出すため
    cfg.chan_mode = DAC_CHANNEL_MODE_ALTER;  // L,R,L,R... 交互変換
    esp_err_t err = dac_continuous_new_channels(&cfg, &handle);
    if (err != ESP_OK) {
      Serial.printf("DAC init failed: %d\n", (int)err);
      handle = nullptr;
      return false;
    }
    err = dac_continuous_enable(handle);
    if (err != ESP_OK) {
      Serial.printf("DAC enable failed: %d\n", (int)err);
      dac_continuous_del_channels(handle);
      handle = nullptr;
      return false;
    }
    idx = 0;
    Serial.printf("Internal DAC start: %d Hz (GPIO25=L / GPIO26=R)\n", hertz);
    return true;
  }

  bool SetRate(int hz) override {
    if (hz == hertz) return true;
    hertz = hz;
    if (handle) {  // サンプルレートが変わったら作り直す
      stop();
      return begin();
    }
    return true;
  }

  // va3: 'd' キーで切り替える誤差フィードバックの ON/OFF
  void SetNoiseShaping(bool on) {
    noiseShaping = on;
    err[0] = err[1] = 0;
  }
  bool NoiseShaping() const { return noiseShaping; }

  bool ConsumeSample(int16_t sample[2]) override {
    if (!handle) return false;
    if (pendingCmd) return false;  // コマンドが来たらデコードを一旦抜けてloopへ戻す
    int16_t ms[2] = { sample[0], sample[1] };
    MakeSampleStereo16(ms);
    // 符号付き16bit -> 符号なし8bit（中心128 = 約1.65V）
    buf[idx++] = convert(0, Amplify(ms[LEFTCHANNEL]));
    buf[idx++] = convert(1, Amplify(ms[RIGHTCHANNEL]));
    if (idx >= (int)sizeof(buf)) {
      // DMAに空きができるまで待つ（これが再生速度の調整になる）
      dac_continuous_write(handle, buf, idx, nullptr, -1);
      idx = 0;
    }
    return true;
  }

  void flush() override {
    if (handle && idx > 0) {
      dac_continuous_write(handle, buf, idx, nullptr, -1);
      idx = 0;
    }
  }

  bool stop() override {
    if (!handle) return false;
    dac_continuous_disable(handle);
    dac_continuous_del_channels(handle);
    handle = nullptr;
    idx = 0;
    return true;
  }

private:
  // 16bit -> 8bit 変換。OFF時は va2 と同じ切り捨て。
  // ON時は丸め誤差を次サンプルへフィードバックする（1次ノイズシェーピング）。
  uint8_t convert(int ch, int16_t v) {
    int32_t x = (int32_t)v + 32768;  // 0..65535
    if (!noiseShaping) return (uint8_t)(x >> 8);
    int32_t total = x + err[ch];
    int32_t q = (total + 128) >> 8;  // 四捨五入
    if (q < 0) q = 0;
    if (q > 255) q = 255;
    int32_t e = total - (q << 8);
    if (e > 127) e = 127;    // フルスケール付近で誤差が溜まり続けないよう制限
    if (e < -128) e = -128;
    err[ch] = (int16_t)e;
    return (uint8_t)q;
  }

  bool noiseShaping = false;
  int16_t err[2] = {0, 0};
  dac_continuous_handle_t handle = nullptr;
  uint8_t buf[2048];  // 1024フレーム分（L/R交互）
  int idx = 0;
};

// 局リスト（シリアルモニタで 1$301C3 を送ると切り替え）
const char *URLS[] = {
  "http://ice1.somafm.com/groovesalad-128-mp3",    // 1: SomaFM Groove Salad
  "http://ice1.somafm.com/sonicuniverse-128-mp3",  // 2: SomaFM Sonic Universe
  "http://ice1.somafm.com/christmas-128-mp3",      // 3: SomaFM Christmas
  "http://ice1.somafm.com/secretagent-128-mp3"  // 4: SomaFM Secret Agent
};
const int N_URLS = sizeof(URLS) / sizeof(URLS[0]);
const char *STATION_NAMES[] = {
  "groovesalad", "sonicuniverse", "christmas", "secretagent"
};
volatile int stationDisplayReq = -1;  // Tch_tsk側で描く (SPIの持ち主を一人にする)

AudioGeneratorMP3 *mp3 = nullptr;
uint32_t stationStartMs = 0;
AudioFileSourceICYStream *file = nullptr;
AudioFileSourceBuffer *buff = nullptr;
AudioOutputInternalDAC *out = nullptr;
int cur = 0;
float gain = 1.00f;  // va3: 初期値 1.00（+ / - キーで変更可）
bool noiseShapingOn = false;  // va3: 局切り替えでも d の状態を保持する

void MDCallback(void *cbData, const char *type, bool isUnicode, const char *string) {
  (void)cbData;
  (void)isUnicode;
  Serial.printf("ICY %s: %s\n", type, string);
}

void stopAll() {
  if (mp3) {
    mp3->stop();
    delete mp3;
    mp3 = nullptr;
  }
  if (buff) {
    delete buff;
    buff = nullptr;
  }
  if (file) {
    delete file;
    file = nullptr;
  }
  if (out) {
    delete out;
    out = nullptr;
  }
}

void startStation(int idx) {
  stopAll();
  cur = ((idx % N_URLS) + N_URLS) % N_URLS;
  Serial.printf("\n=== Station %d: %s\n", cur + 1, URLS[cur]);
  stationDisplayReq = cur;
  if (prefs.getInt("lastStation", -1) != cur) prefs.putInt("lastStation", cur);
  logHeap("station start");
  file = new AudioFileSourceICYStream(URLS[cur]);
  file->RegisterMetadataCB(MDCallback, nullptr);
  buff = new AudioFileSourceBuffer(file, 16 * 1024);  // va2: LCD+SDと同居のため64KB->32KB（約2秒分）
  out = new AudioOutputInternalDAC();
  out->SetGain(gain);
  out->SetNoiseShaping(noiseShapingOn);
  mp3 = new AudioGeneratorMP3();
  logHeap("before mp3 begin");
  bool beginOk = mp3->begin(buff, out);
  stationStartMs = millis();
  Serial.printf("mp3 begin=%d isRunning=%d\n", beginOk ? 1 : 0,
                mp3->isRunning() ? 1 : 0);
  logHeap("after mp3 begin");
}

void Tch_cal(void)
{
  // タッチが使用可能な場合のキャリブレーションを行います。（省略可）
  lcd.setTextSize((std::max(lcd.width(), lcd.height()) + 255) >> 8);
  if (lcd.touch())
  {
    if (lcd.width() < lcd.height()) lcd.setRotation(lcd.getRotation() ^ 1);

    // 画面に案内文章を描画します。
    lcd.setTextDatum(textdatum_t::middle_center);
    lcd.drawString("touch the arrow marker.", lcd.width()>>1, lcd.height() >> 1);
    lcd.setTextDatum(textdatum_t::top_left);

    // タッチを使用する場合、キャリブレーションを行います。画面の四隅に表示される矢印の先端を順にタッチしてください。
    std::uint16_t fg = TFT_WHITE;
    std::uint16_t bg = TFT_BLUE;
    if (lcd.isEPD()) std::swap(fg, bg);
    uint16_t cal[8];
    if (prefs.getBytesLength("touchCal") == sizeof(cal) &&
        prefs.getBytes("touchCal", cal, sizeof(cal)) == sizeof(cal)) {
      lcd.setTouchCalibrate(cal);
      Serial.println("touch calibration loaded from NVS");
    } else {
      lcd.calibrateTouch(cal, fg, bg, std::max(lcd.width(), lcd.height()) >> 3);
      prefs.putBytes("touchCal", cal, sizeof(cal));
      Serial.println("touch calibration saved to NVS");
    }
  }
}


void serialTask(void *arg) {
  for (;;) {
    if (Serial.available()) {
      char c = Serial.read();
      if (c == '\r' || c == '\n' || c == ' ') continue;
      Serial.printf("[key %c]\n", c);
      pendingCmd = c;
    }
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

void Tch_tsk(void *arg) 
{
  for (;;) 
  {
#if 1
    if (lcd.getTouch(&Ty, &Tx))
    {
      Serial.printf("X %d Y %d\n", Tx, Ty);
      if((Tx >= BOX_LO1) && (Tx <= (BOX_LO1 + BOX_WID)) && (pendingCmd == 0))
      {
        if((Ty >= BOX_PIC)            && (Ty <= (BOX_WID * 1) - BOX_PIC))     
          pendingCmd = '1';
        else if((Ty >= (BOX_WID * 1))   && (Ty <= (BOX_WID * 2) - BOX_PIC))    
          pendingCmd = '2';
        else if((Ty >= (BOX_WID * 2)) && (Ty <= (BOX_WID * 3) - BOX_PIC))    
          pendingCmd = '3';
        else if((Ty >= (BOX_WID * 3)) && (Ty <= (BOX_WID * 4) - BOX_PIC))    
          pendingCmd = '4';
        else
          pendingCmd = 0;
        Serial.printf("Tch %c\n", pendingCmd);
      } 
    }
    else
    {
      Tx = 0; Ty = 0;
    }
#endif

   if (stationDisplayReq >= 0)
   {
     int idx = stationDisplayReq;
     stationDisplayReq = -1;
     lcd.fillRect(5, 237, 230, 22, TFT_GREEN);
     lcd.setTextColor(TFT_BLACK, TFT_GREEN);
     lcd.setTextSize(2);
     lcd.setTextDatum(textdatum_t::middle_center);
     lcd.drawString(STATION_NAMES[idx], 120, 248);
   }

   if(++Tmr >= 10)
   {
     Tmr = 0;
     snowTick();  // 12-21-H: タッチと同じタスクで描く (SPIの持ち主を一人にする)
   }

   vTaskDelay(10 / portTICK_PERIOD_MS);

  }
}

void snowTask(void*) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(100));
    snowDue = true;          // 旗だけ。lcdには触らない
  }
}

void logHeap(const char *where) {
  Serial.printf("[heap] %-18s free=%u maxAlloc=%u\n", where,
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
}

#define BUTTON_W 42
#define BUTTON_H 42
#define BUTTON_R 4

void Btn_wrt_chr(uint16_t col, uint16_t row, uint16_t clr, char *k, uint16_t Btn_Clr)
{
  sprite.fillRoundRect(col, row, BUTTON_W, BUTTON_H, BUTTON_R, clr);   //White BUTTON1
  sprite.drawRoundRect(col, row, BUTTON_W, BUTTON_H, BUTTON_R, Btn_Clr);  //White frame
  sprite.setCursor((col + 4), (row + 12));
  sprite.setTextColor(TFT_BLACK);
  sprite.setTextSize(2);
  sprite.println(k);
}

void Dsp_ini(void) 
{
  logHeap("before sprite");
  Serial.printf("XMAS1 exists=%d\n", SD.exists("/XMAS1.png") ? 1 : 0);
  // 12-21-G: spriteを横帯に分けて、PNG展開の作業領域を空ける
  for (int bandY = 0; bandY < 230; bandY += 58) {
    int bandH = min(58, 230 - bandY);
    void *sprBuf = sprite.createSprite(230, bandH);
    Serial.printf("band y=%d h=%d createSprite=%p\n", bandY, bandH, sprBuf);
    logHeap("after band sprite");
    sprite.fillScreen(TFT_BLACK);
    bool pngOk = sprite.drawPngFile(SD, "/XMAS1.png", 0, -bandY,
                                    230, 230, 0, 0, 0.5f, 0.5f);
    Serial.printf("band y=%d drawPngFile=%d center=%06x\n", bandY,
                  pngOk ? 1 : 0,
                  (unsigned)sprite.readPixel(115, bandH / 2));
    bgCaptureBand(bandY, bandH);
    sprite.pushSprite(5, 5 + bandY);
  }

  sprite.createSprite(50, 50);  // 幅50、高さ50でスプライトを作成。
  sprite.fillScreen(TFT_GREEN);  // LCD背景色
  Btn_wrt_chr(0, 0, TFT_BROWN, (char *)Ch_n[0], TFT_WHITE);
  sprite.pushSprite((BOX_PIC + 4), (BOX_LO1 + 4)); 
  
  sprite.createSprite(50, 50);  // 幅50、高さ50でスプライトを作成。
  sprite.fillScreen(TFT_GREEN);  // LCD背景色
  Btn_wrt_chr(0, 0, TFT_RED, (char *)Ch_n[1], TFT_WHITE);
  sprite.pushSprite(((BOX_WID * 1)) + 4, (BOX_LO1 + 4)); 

  sprite.createSprite(50, 50);  // 幅50、高さ50でスプライトを作成。
  sprite.fillScreen(TFT_GREEN);  // LCD背景色
  Btn_wrt_chr(0, 0, TFT_ORANGE, (char *)Ch_n[2], TFT_WHITE);
  sprite.pushSprite(((BOX_WID * 2) + 4), (BOX_LO1 + 4)); 

  sprite.createSprite(50, 50);  // 幅50、高さ50でスプライトを作成。
  sprite.fillScreen(TFT_GREEN);  // LCD背景色
  Btn_wrt_chr(0, 0, TFT_YELLOW, (char *)Ch_n[3], TFT_WHITE);
  sprite.pushSprite(((BOX_WID * 3) + 4), (BOX_LO1 + 4)); 

  // spriteは帯ごとに解放済み
  sprite.deleteSprite();
}


void setup() {
  Serial.begin(115200);
  delay(500);
  logHeap("setup start");

  //Clieit SDC VSPI objects
  vspi = new SPIClass(VSPI);
  // SPIバスとパネルの初期化を実行すると使用可能になります。
  prefs.begin("esp32radio", false);
  lcd.init();
#if 1  // 12-21-H: タッチ校正は必要なので戻す
  Tch_cal();    // タッチが使用可能な場合のキャリブレーションを行います。（省略可）
#endif
  lcd.setRotation(0);

  lcd.fillScreen(TFT_GREEN);  // LCD背景色

  // SD use  SPI INIt(SCLK=18, MISO=19, MOSI=23, CS=5）
  vspi->begin(SDC_SCLK, SDC_MISO, SDC_MOSI, SDCS);  //SCLK, MISO, MOSI, SS
  if (SD.begin(SDCS, *vspi, 10000000))  // 12-21-D: 試験スケッチと同じ形
  {
    Serial.println("SD detect!");
    Dsp_ini();
  } else {
    Serial.println("SD failed!");
    lcd.fillScreen(TFT_BLACK);  // LCD背景色
  }

  logHeap("after LCD+SD");
  // ESP32 Wi-fi DAC おディオ初期化
  Serial.println("\nESP32 WiFi Radio v5 (internal DAC GPIO25/26)");
  Serial.println("keys: 1-3=station, +=vol up, -=vol down, n=next, d=noise shaping on/off");

  WiFi.mode(WIFI_STA);
  WiFi.begin(SSID, PASSWORD);
  Serial.print("WiFi connecting");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.printf("\nWiFi OK, IP=%s\n", WiFi.localIP().toString().c_str());

  logHeap("after WiFi");
  xTaskCreatePinnedToCore(serialTask, "serial", 4096, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(Tch_tsk, "touch", 4096, nullptr, 1, nullptr, 0); 
//  xTaskCreatePinnedToCore(snowTask, "snow", 4096, nullptr, 1, nullptr, 0); 
  startStation(prefs.getInt("lastStation", 0));
}

void loop() 
{

  if (mp3 && mp3->isRunning()) 
  {
    if (!mp3->loop()) {
      if (!pendingCmd) {
        Serial.printf("stream ended after %lu ms fill=%lu fileOpen=%d, restart\n",
                      (unsigned long)(millis() - stationStartMs),
                      buff ? (unsigned long)buff->getFillLevel() : 0UL,
                      (file && file->isOpen()) ? 1 : 0);
        startStation(cur);
      }
    }
  }

  if (pendingCmd)
  {
    char c = pendingCmd;
    pendingCmd = 0;
    if (c >= '1' && c <= '0' + N_URLS) startStation(c - '1');
    else if (c == 'n') startStation(cur + 1);
    else if (c == 'C') {
      prefs.remove("touchCal");
      Serial.println("touch calibration cleared, restart");
      delay(100);
      ESP.restart();
    }
    else if (c == '+' && out) {
      gain = min(1.0f, gain + 0.05f);
      out->SetGain(gain);
      Serial.printf("gain=%.2f\n", gain);
    } else if (c == '-' && out) {
      gain = max(0.0f, gain - 0.05f);
      out->SetGain(gain);
      Serial.printf("gain=%.2f\n", gain);
    } else if (c == 'd' && out) {
      noiseShapingOn = !noiseShapingOn;
      out->SetNoiseShaping(noiseShapingOn);
      Serial.printf("noise shaping %s (gain=%.2f)\n",
      out->NoiseShaping() ? "ON" : "OFF", gain);
    }
  }
  // 12-21-H: 雪はTch_tsk側で描く。loop()はMP3に専念する。
}
