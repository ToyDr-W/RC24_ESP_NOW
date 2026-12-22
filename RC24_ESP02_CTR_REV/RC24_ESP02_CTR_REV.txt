// ESP-WROOM-02 (ESP8266) コントローラー側 改訂版スケッチ (オリジナルピン配列準拠)
// 機能: 空きch自動選択(1/6/11ch)・起動時中立校正・CCP/FULL自動判別

#include <ESP8266WiFi.h>
#include <espnow.h>

//==============================================
// アプリケーション設定値
//==============================================
#define LOOP_TMR      50    // 送信周期[ms]

//==============================================
// ポート割当て (オリジナルESP-WROOM-02回路図準拠)
// ※ 7番ピン(IO2)は起動時HIGH必須(10kΩプルアップ)のため未使用
//==============================================
#define LED_STS       16    // 通信状態表示 (IO16: 正論理 HIGHで点灯)
#define SW_FWD        14    // 前進 SW (IO14: 負論理・内部プルアップ)
#define SW_BAK        12    // 後進 SW (IO12: 負論理・内部プルアップ)
#define SW_LFT        4     // 左折 SW (IO4: 負論理・内部プルアップ)
#define SW_RGT        5     // 右折 SW (IO5: 負論理・内部プルアップ)
#define SW_TRB        13    // ターボ SW (IO13: 負論理・内部プルアップ)
#define SW_MODE       3     // 汎用SW動作モード (IO3/RXD: H=モーメンタリ, L=トグル)
#define SW_GPOUT      0     // 汎用SW入力 / DL兼用 (IO0: 負論理・内部プルアップ)

//==============================================
// 大域変数・通信構造体
//==============================================
static uint8_t bdy_mac[6];
static volatile uint8_t pear_sts = 0; // 0:未接続, 1:受信済, 2:登録完了
static uint8_t active_channel = 1;

struct __attribute__((packed)) SEND_MSG {
  uint8_t drv;
  uint8_t str;
  uint8_t trb;
  uint8_t gpout;
} send_msg;

struct __attribute__((packed)) RECV_MSG {
  char id[4];
  uint8_t bdy_mac[6];
} recv_msg;

static bool is_ccpd_mode = false;
static int vol_cal = 512;

//==============================================
// 空きチャンネル自動選択関数 (1, 6, 11chから最適を選択)
//==============================================
uint8_t selectBestChannel() {
  Serial.println("Scanning Wi-Fi channels (1, 6, 11)...");
  int n = WiFi.scanNetworks(false, true);
  int score[14] = {0};

  for (int i = 0; i < n; i++) {
    int ch = WiFi.channel(i);
    int rssi = WiFi.RSSI(i);
    if (ch >= 1 && ch <= 13) {
      score[ch] += (100 + rssi);
    }
  }
  WiFi.scanDelete();

  uint8_t candidates[] = {1, 6, 11};
  uint8_t best_ch = 1;
  int min_score = 999999;

  for (uint8_t ch : candidates) {
    Serial.printf("  CH %2d: Interference Score = %d\n", ch, score[ch]);
    if (score[ch] < min_score) {
      min_score = score[ch];
      best_ch = ch;
    }
  }
  Serial.printf("=> Selected Best Channel: %d\n", best_ch);
  return best_ch;
}

//==============================================
// 送信・受信コールバック関数
//==============================================
void send_cb(uint8_t *mac, uint8_t sendStatus) {
  // 正論理LED: 送信成功(0)で点灯(HIGH)、失敗で消灯(LOW)
  digitalWrite(LED_STS, (sendStatus == 0) ? HIGH : LOW);
}

void recv_cb(uint8_t *mac, uint8_t *data, uint8_t len) {
  if (len != sizeof(recv_msg)) return;

  memcpy(&recv_msg, data, sizeof(recv_msg));
  if (memcmp(recv_msg.id, "RC24", 4) != 0) return;

  if (pear_sts == 0) {
    memcpy(bdy_mac, recv_msg.bdy_mac, 6);
    pear_sts = 1;
  }
}

//==============================================
// 初期設定
//==============================================
void setup(void) {
  // IO3(RXD)をモード切替SWとして使うため、シリアルはTX専用で初期化
  Serial.begin(115200, SERIAL_8N1, SERIAL_TX_ONLY);
  Serial.println("\n--- RC24 CTR (ESP02 REV) START ---");

  // ピン初期化
  pinMode(LED_STS, OUTPUT);
  digitalWrite(LED_STS, LOW);

  pinMode(SW_FWD, INPUT_PULLUP);
  pinMode(SW_BAK, INPUT_PULLUP);
  pinMode(SW_LFT, INPUT_PULLUP);
  pinMode(SW_RGT, INPUT_PULLUP);
  pinMode(SW_TRB, INPUT_PULLUP);
  pinMode(SW_MODE, INPUT_PULLUP);
  pinMode(SW_GPOUT, INPUT_PULLUP);

  // 起動直後にTOUT(A0)を読んで制御方式と中立点を決定（電源投入順のズレを防止）
  delay(50);
  int r = system_adc_read();
  if (r > 256 && r < 768) {
    is_ccpd_mode = true;
    vol_cal = r;
    Serial.printf("Mode: CCPD (Center ADC = %d)\n", vol_cal);
  } else {
    is_ccpd_mode = false;
    Serial.printf("Mode: FULL ACTION (ADC = %d)\n", r);
  }

  // Wi-Fi 初期化 & ベストチャンネル自動決定
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  active_channel = selectBestChannel();
  wifi_set_channel(active_channel);

  // ESP-NOW 初期化
  if (esp_now_init() != 0) {
    Serial.println("esp_now_init ERROR");
    ESP.restart();
  }
  esp_now_set_self_role(ESP_NOW_ROLE_COMBO);
  esp_now_register_send_cb(send_cb);
  esp_now_register_recv_cb(recv_cb);

  send_msg.gpout = 32; // 汎用出力初期値OFF
  Serial.println("Setup OK. Waiting for Body...");
}

//==============================================
// メインループ
//==============================================
void loop(void) {
  static uint8_t gpout_hst = 0;
  delay(LOOP_TMR);

  // 1. 車体からのペアリング信号待ち
  if (pear_sts == 0) {
    static uint8_t blink = 0;
    digitalWrite(LED_STS, ((blink++ / 5) % 2 == 0) ? HIGH : LOW);
    return;
  }

  // 2. 車体MACアドレスの登録（1回のみ実行）
  if (pear_sts == 1) {
    if (esp_now_add_peer(bdy_mac, ESP_NOW_ROLE_COMBO, active_channel, NULL, 0) == 0) {
      esp_now_unregister_recv_cb();
      pear_sts = 2;
      Serial.println("Pairing Complete!");
    }
  }

  // 3. 前後進の設定
  if (!is_ccpd_mode) {
    // フルアクション制御
    if (!digitalRead(SW_FWD))      send_msg.drv = 224;
    else if (!digitalRead(SW_BAK)) send_msg.drv = 32;
    else                           send_msg.drv = 128;
  } else {
    // CCPデジプロ制御 (10bit ADC: 0〜1023 を 0〜255 にスケーリング)
    int diff = system_adc_read() - vol_cal;
    if (abs(diff) < 20) {
      send_msg.drv = 128; // 不感帯（ニュートラル）
    } else {
      int val = 128 + (diff * 127) / 300;
      if (val > 255) val = 255;
      if (val < 0)   val = 0;
      send_msg.drv = (uint8_t)val;
    }
  }

  // 4. 右左折の設定
  if (!digitalRead(SW_LFT))      send_msg.str = 224;
  else if (!digitalRead(SW_RGT)) send_msg.str = 32;
  else                           send_msg.str = 128;

  // 5. ターボの設定
  send_msg.trb = (!digitalRead(SW_TRB)) ? 224 : 32;

  // 6. 汎用プッシュボタンの設定（モーメンタリ / トグル切替・チャタリング対策4ビット監視）
  if (digitalRead(SW_MODE)) {
    send_msg.gpout = (!digitalRead(SW_GPOUT)) ? 224 : 32;
  } else {
    gpout_hst = (gpout_hst << 1) | (!digitalRead(SW_GPOUT) ? 1 : 0);
    if ((gpout_hst & 0x0F) == 0x01) {
      send_msg.gpout = (send_msg.gpout < 128) ? 224 : 32;
    }
  }

  // 7. 車体側へ送信
  esp_now_send(bdy_mac, (uint8_t *)&send_msg, sizeof(send_msg));
}
