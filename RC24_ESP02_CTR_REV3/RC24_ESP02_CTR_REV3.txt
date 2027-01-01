// 【Status: Beta / 検証版】コンパイル確認済・実機フィールドテスト中
// ※安定稼働実績のある従来版は「RC24NOW（ESP02版）」をご利用ください。

// Original Base Project: 名張市つつじが丘おもちゃ病院 院長 Dr.大泉 (Google Drive公開版 RC24)
// Modified & Ported by ToyDr-W for ESP-WROOM-02 (ESP8266) [RC24_ESP02_CTR_REV3]
// 継承・拡張: 最初の車体MAC固定・CCP/FULL自動判別・モーメンタリ/トグル切替を継承し、狭角VR対応中立校正を追加
// REV3変更点: 統合版v1.1.1-beta.2の最新機能を取り込み。
//   ・送信失敗が続いても相手MACを書き替えず元の車体への送信を続ける（Dr.大泉氏の助言）
//   ・コントローラー側だけリセットした場合は候補chを巡回してhelloを放送し、
//     固定済み相手とMACが一致した車体だけの返信を受けて当初のペアへ復旧
//   ・チャンネル方式はスキャン(候補1/3/6/8/11ch、隣接ch重み付き、初期値)／固定CH3を冒頭定義で選択可能

#include <ESP8266WiFi.h>
#include <espnow.h>

//==============================================
// アプリケーション設定値
//==============================================
#define LOOP_TMR        50    // 送信周期 [ms]
#define HELLO_SEARCH_DELAY_MS 2000 // 未ペアでこの時間待っても車体放送が無ければhello探索へ移る [ms]
#define HELLO_DWELL_MS        150  // hello探索で1chに滞在する時間 [ms]

// チャンネル方式の選択（車体側・コントローラー側で必ず同じ設定にすること）
#define RC24_USE_CHANNEL_SCAN  1
#define RC24_FIXED_CHANNEL     3
const uint8_t SCAN_CHANNELS[] = {1, 3, 6, 8, 11};
const uint8_t NUM_CHANNELS = sizeof(SCAN_CHANNELS) / sizeof(SCAN_CHANNELS[0]);

// トイラジコン狭角スティック（直列分圧＋VR / 10bit ADC: 0〜1023）用パラメータ
// ※ESP32系(12bit: DEADZONE=100, MAX_SPAN=750)の約1/4スケールに最適化
#define VR_DEADZONE     25    // 中心付近の遊び（不感帯 ADCカウント幅）
#define VR_MAX_SPAN     190   // 不感帯を超えてからフル出力(0/255)に達するADC振れ幅

//==============================================
// ポート割当て (既存ESP-WROOM-02回路図のまま)
//==============================================
#define LED_STS       16    // 通信状態表示 (IO16: 正論理 HIGHで点灯)
#define SW_FWD        14    // 前進 SW (IO14: 負論理・内部プルアップ)
#define SW_BAK        12    // 後進 SW (IO12: 負論理・内部プルアップ)
#define SW_LFT        4     // 左折 SW (IO4: 負論理・内部プルアップ)
#define SW_RGT        5     // 右折 SW (IO5: 負論理・内部プルアップ)
#define SW_TRB        13    // ターボ SW (IO13: 負論理・内部プルアップ)
#define SW_MODE       2     // 汎用SW動作モード (IO2: H=モーメンタリ, L=トグル)
#define SW_GPOUT      0     // 汎用SW入力 / DL兼用 (IO0: 負論理・内部プルアップ)

//==============================================
// 大域変数・通信構造体
//==============================================
static uint8_t BCAST_MAC[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
static uint8_t bdy_mac[6];
static uint8_t ctr_mac[6];
static volatile uint8_t recv_channel = RC24_FIXED_CHANNEL;
static volatile uint8_t pear_sts = 0; // 0:未接続, 1:受信済, 2:登録完了
static uint8_t active_channel = 1;

struct __attribute__((packed)) SEND_MSG {
  uint8_t drv;    // 前後進 (0〜255, 中立128)
  uint8_t str;    // ステアリング (0〜255, 中立128)
  uint8_t trb;    // ターボ
  uint8_t gpout;  // プッシュボタン制御値
} send_msg;

struct __attribute__((packed)) RECV_MSG {
  char id[4];         // 識別子 "RC24"
  uint8_t bdy_mac[6]; // 車体側MACアドレス
} recv_msg;

struct __attribute__((packed)) HELLO_MSG {
  char id[4];
  uint8_t ctr_mac[6];
} hello_msg;

static bool is_ccpd_mode = false;
static int vol_cal = 512;

//==============================================
// 空きチャンネル自動選択関数 (候補1/3/6/8/11ch、隣接chの重なりを重み付け)
uint8_t selectBestChannel() {
#if !RC24_USE_CHANNEL_SCAN
  Serial.printf("Channel mode: FIXED CH%d\n", RC24_FIXED_CHANNEL);
  return RC24_FIXED_CHANNEL;
#else
  Serial.println("Channel mode: SCAN (candidates 1/3/6/8/11)");
  int n = WiFi.scanNetworks(false, true);
  long score[NUM_CHANNELS] = {0};
  static const int weight[] = {16, 8, 4, 2, 1}; // ch距離0,1,2,3,4
  for (int i = 0; i < n; i++) {
    int ap_ch = WiFi.channel(i);
    int strength = 100 + WiFi.RSSI(i);
    if (strength < 0) strength = 0;
    if (ap_ch < 1 || ap_ch > 13) continue;
    for (uint8_t c = 0; c < NUM_CHANNELS; c++) {
      int dist = abs(ap_ch - (int)SCAN_CHANNELS[c]);
      if (dist <= 4) score[c] += (long)strength * weight[dist];
    }
  }
  WiFi.scanDelete();
  uint8_t best_idx = 0;
  for (uint8_t c = 0; c < NUM_CHANNELS; c++) {
    Serial.printf("  CH %2d: Interference Score = %ld\n", SCAN_CHANNELS[c], score[c]);
    if (score[c] < score[best_idx]) best_idx = c;
  }
  Serial.printf("=> Selected Best Channel: %d\n", SCAN_CHANNELS[best_idx]);
  return SCAN_CHANNELS[best_idx];
#endif
}

//==============================================
// 送信・受信コールバック関数
//==============================================
void send_cb(uint8_t *mac, uint8_t sendStatus) {
  if (pear_sts != 2) return; // 未ペア時は点滅表示を上書きしない (hello放送の送信結果で点灯に変わるバグ修正)
  // 正論理LED: 送信成功(0)で点灯(HIGH)、失敗で消灯(LOW)
  digitalWrite(LED_STS, (sendStatus == 0) ? HIGH : LOW);
}

void recv_cb(uint8_t *mac, uint8_t *data, uint8_t len) {
  if (len != sizeof(recv_msg)) return;

  memcpy(&recv_msg, data, sizeof(recv_msg));
  if (memcmp(recv_msg.id, "RC24", 4) != 0) return;

  // 最初に受け取った車体のMACアドレスをRAMに固定し、以後のペアリング受信を無視
  if (pear_sts == 0) {
    memcpy(bdy_mac, recv_msg.bdy_mac, 6);
    recv_channel = active_channel;
    pear_sts = 1;
  }
}

//==============================================
// 初期設定
//==============================================
void setup(void) {
  Serial.begin(115200);
  Serial.println("\n--- RC24 CTRL (ESP02 REV3) START ---");

  // ピン初期化
  pinMode(LED_STS, OUTPUT);
  digitalWrite(LED_STS, LOW); // 正論理：消灯

  pinMode(SW_FWD, INPUT_PULLUP);
  pinMode(SW_BAK, INPUT_PULLUP);
  pinMode(SW_LFT, INPUT_PULLUP);
  pinMode(SW_RGT, INPUT_PULLUP);
  pinMode(SW_TRB, INPUT_PULLUP);
  pinMode(SW_MODE, INPUT_PULLUP);
  pinMode(SW_GPOUT, INPUT_PULLUP);

  // 起動直後にTOUT(A0)を4回平均で読んで制御方式と中立点を決定（起動ノイズ除去）
  delay(50);
  int sum = 0;
  for (int i = 0; i < 4; i++) {
    sum += system_adc_read();
    delay(5);
  }
  int r = sum / 4;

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
  esp_now_add_peer(BCAST_MAC, ESP_NOW_ROLE_COMBO, 0, NULL, 0);
  WiFi.macAddress(ctr_mac);
  memcpy(hello_msg.id, "RC2H", 4);
  memcpy(hello_msg.ctr_mac, ctr_mac, 6);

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
  //    起動直後は選んだchで車体の放送を待つ。一定時間待っても放送が無ければ
  //    コントローラー側だけリセットした場合とみなし、候補chを巡回してhelloを放送する。
  if (pear_sts == 0) {
    static uint8_t blink = 0;
    static unsigned long unpaired_since = 0;
    static unsigned long last_hop = 0;
    static uint8_t search_idx = 0;
    unsigned long now = millis();
    if (unpaired_since == 0) unpaired_since = now;
    digitalWrite(LED_STS, ((blink++ / 5) % 2 == 0) ? HIGH : LOW);
    if (now - unpaired_since >= HELLO_SEARCH_DELAY_MS) {
#if RC24_USE_CHANNEL_SCAN
      if (now - last_hop >= HELLO_DWELL_MS) {
        last_hop = now;
        active_channel = SCAN_CHANNELS[search_idx];
        search_idx = (search_idx + 1) % NUM_CHANNELS;
        wifi_set_channel(active_channel);
      }
#endif
      esp_now_send(BCAST_MAC, (uint8_t *)&hello_msg, sizeof(hello_msg));
    }
    return;
  }

  // 2. 車体MACアドレスの登録（1回のみ実行・RAM固定）
  if (pear_sts == 1) {
    active_channel = recv_channel;
    if (esp_now_add_peer(bdy_mac, ESP_NOW_ROLE_COMBO, active_channel, NULL, 0) == 0) {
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
    // CCPデジプロ制御（直列分圧＋トイラジコン狭角スティック最適化 / 10bit ADC）
    int adc_sum = 0;
    for (int i = 0; i < 4; i++) {
      adc_sum += system_adc_read();
    }
    int diff = (adc_sum / 4) - vol_cal;

    if (abs(diff) < VR_DEADZONE) {
      send_msg.drv = 128; // 中心不感帯（ニュートラル）
    } else {
      // 不感帯を超えた分から比例計算し、狭角スティックでも滑らかにフル出力(0/255)へ到達させる
      int active_diff = (diff > 0) ? (diff - VR_DEADZONE) : (diff + VR_DEADZONE);
      int val = 128 + (active_diff * 127) / VR_MAX_SPAN;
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
    // モーメンタリ動作（押している間だけON）
    send_msg.gpout = (!digitalRead(SW_GPOUT)) ? 224 : 32;
  } else {
    // トグル動作（押すたびにON/OFF反転・チャタリング対策4ビット監視）
    gpout_hst = (gpout_hst << 1) | (!digitalRead(SW_GPOUT) ? 1 : 0);
    if ((gpout_hst & 0x0F) == 0x01) {
      send_msg.gpout = (send_msg.gpout < 128) ? 224 : 32;
    }
  }

  // 7. 固定した車体側MACへ送信。失敗が続いても相手MACは書き替えない
  esp_now_send(bdy_mac, (uint8_t *)&send_msg, sizeof(send_msg));
}
