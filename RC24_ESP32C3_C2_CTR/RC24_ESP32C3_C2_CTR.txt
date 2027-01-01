// 【Status: Beta / 検証版】ESP32-C3 / ESP8684(C2) 共通・統一ピン配列版
// Original Base Project: 名張市つつじが丘おもちゃ病院 院長 Dr.大泉 (RC24)
// Modified & Unified by ToyDr-W [RC24_ESP32C3_C2_CTR]
// 機能: 1ファイル両対応・chスキャン(1/3/6/8/11ch)／固定CH3選択・起動時中立校正(8回平均)・CCP/FULL自動判別
// REV5変更点: GitHub公開版v1.1.0-beta.4(ESP32C3_CTR_REV2 / ESP8684_CTR)の
//   狭角スティック最適化を取り込み。CCP読み取りを4回平均化し、
//   中心不感帯VR_DEADZONEとフル出力到達幅VR_MAX_SPANによる比例計算に変更。
//   判別ジャンパ(IO3/IO1)は取り込まず、IO0電圧自動判別(47kΩ常設)を維持。
// v1.1.1-beta.2変更点: Dr.大泉氏の助言により、送信失敗が続いても相手MACを
//   書き替えず元の車体への送信を続ける方式へ変更（再ペアリング・再スキャンを廃止）。
//   コントローラーだけリセットした場合は、候補chを巡回してhelloを放送し、固定済み相手と
//   MACが一致した車体だけの返信を受けて当初のペアへ復旧する。
// v1.1.1-beta.3変更点: 車体側の電源方針変更に伴う版数統一のみ。
//   コントローラー側の動作変更なし。
// ボリューム回路(決定値): 3.3V-2.2kΩ-5kΩVR-GND、ワイパーをIO0へ接続。
//   IO0-3.3V間に47kΩプルアップ常設(FULL時はVR未接続でADC上限→自動判別)。
//   ワイパー-GND間に0.01μF(ノイズ対策)。判別ジャンパは不要。
// 【基板設計上の注意】
// ・両モジュールとも19ピン。9番ピンと19番ピンはGNDであり、19番GNDも基板で確実に接続すること。
// ・13番ピン(C3:IO18 / C2:NC)と14番ピン(C3:IO19 / C2:IO18)は共通基板では開放する。
// ・ストラップピンはスケッチ開始前に判定されるため、内部プルアップ設定では代替できない場合がある。
//   EN・IO2・IO8は外部回路で起動時レベルを保証すること。IO9は内部弱プルアップがあるが、
//   配線が長い場合やノイズが懸念される場合は外部プルアップを推奨する。

#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>

#define RC24_FW_VERSION "v1.1.1-beta.4"  // 統合版（旧作業名: 統合版REV5）

//==============================================
// アプリケーション設定値
//==============================================
#define LOOP_TMR      50    // 送信周期[ms]

// トイラジコン狭角スティック（2.2kΩ直列分圧＋5kΩ VR）用パラメータ（REV5で取込）
// 操作角度が狭く両端が平坦なスティックでも、滑らかにフル出力(0/255)へ到達させる。
// 比較元(ESP32C3_CTR_REV2 / ESP8684_CTR)と分圧回路(2.2kΩ+5kΩVR)・ADC仕様
// (12bit/11dB・約0〜2.5V)が同一のため、定数はそのまま採用する。
// 47kΩプルアップ常設による中心電圧のずれは起動時中立校正で吸収され、
// ゲインへの影響も数%程度で無視できる。
// ※乾電池2本3.0V直結でフル出力に届かない場合は、VR_MAX_SPANを
//   750×(3.0/3.3)≒680へ下げると同等の到達角度になる（実機で確認）。
#define VR_DEADZONE   100   // 中心付近の遊び（不感帯 ADCカウント幅、約0.06V相当）
#define VR_MAX_SPAN   750   // 不感帯を超えてからフル出力(0/255)に達するADC振れ幅（約0.46V相当）

//==============================================
// チャンネル方式の選択（車体側・コントローラー側で必ず同じ設定にすること）
// 1: chスキャン方式（初期値） 起動時に周囲をスキャンし、候補chから最適なものを選ぶ
// 0: 固定チャンネル方式 両者とも RC24_FIXED_CHANNEL を使用する
//==============================================
#define RC24_USE_CHANNEL_SCAN  1
#define RC24_FIXED_CHANNEL     3
// ペアリング時の近接判定（初期案・実機測定で確定する）
// 電源投入直後の未ペア状態で、受信RSSIがこの値以上の相手だけを
// ペアリング対象にする。近づけて電源を入れる運用を前提とし、
// 隣の机の相手との誤ペアを防ぐ。ペア成立後は判定しない。
// hello復旧はMAC一致が条件のため判定対象外。
#define RC24_PAIR_RSSI_MIN     (-60)  // [dBm] 初期案
#define HELLO_SEARCH_DELAY_MS  2000 // 未ペアでこの時間待っても車体放送が無ければhello探索へ移る[ms]
#define HELLO_DWELL_MS         150  // hello探索で1chに滞在する時間[ms]

const uint8_t SCAN_CHANNELS[] = {1, 3, 6, 8, 11};
const uint8_t NUM_CHANNELS = sizeof(SCAN_CHANNELS) / sizeof(SCAN_CHANNELS[0]);

//==============================================
// ポート割当て (ESP32-C3-WROOM-02 / ESP8684-WROOM-02C 完全共通配置)
// ※ 13番ピン(C2でNC)および14番ピンは不使用とし、両チップでGPIO番号を完全統一
//==============================================
#define LED_STS       8     // 7番ピン : IO8  (通信状態表示・負論理 / 外部10kΩプルアップ必須)
#define SW_FWD        4     // 3番ピン : IO4  (前進 SW・負論理・内部プルアップ)
#define SW_BAK        5     // 4番ピン : IO5  (後進 SW・負論理・内部プルアップ)
#define SW_LFT        10    // 10番ピン: IO10 (左折 SW・負論理・内部プルアップ)
#define SW_RGT        7     // 6番ピン : IO7  (右折 SW・負論理・内部プルアップ)
#define SW_TRB        6     // 5番ピン : IO6  (ターボ SW・負論理・内部プルアップ)
#define SW_MODE       3     // 15番ピン: IO3  (汎用SW動作モード: H=モーメンタリ, L=トグル)
#define SW_GPOUT      9     // 8番ピン : IO9  (汎用SW入力 / 書込兼用・負論理・内部プルアップ)
#define VOL1          0     // 18番ピン: IO0  (前後進ボリューム・ワイパー / FULL時はVR未接続・47kΩプルアップで判別)

// 【起動時HIGH必須】2番ピン EN : チップ有効化入力。外部10kΩで3.3Vへプルアップし、開放禁止。
//                                  リセット時はGNDへ短絡する。内部プルでは代替できない。
// 【起動時HIGH必須】16番ピン IO2: 未使用。外部10kΩで3.3Vへプルアップする。
//                                  ESP32-C3ではストラップピン、ESP8684(C2)では通常ピン。
// 【起動時HIGH必須】7番ピン IO8 : LED_STS（通信状態表示・負論理、LOWで点灯）。
//                                  LEDと抵抗で3.3Vへ接続するとともに、外部10kΩで別途プルアップする。
//                                  書き込み時もHIGHを維持すること。
// 【起動時HIGH必須】8番ピン IO9 : SW_GPOUT（汎用スイッチ入力・負論理／書き込み兼用）。
//                                  スイッチでGNDへ接続し、内部プルアップでHIGHを保つ。
//                                  配線が長い場合は外部10kΩプルアップを推奨する。
//                                  押したまま電源投入すると書き込みモードになるため、起動時は押さないこと。
//==============================================
// 大域変数・通信構造体
//==============================================
static uint8_t BCAST_MAC[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
static uint8_t bdy_mac[6];
static uint8_t ctr_mac[6];
static volatile uint8_t recv_channel = RC24_FIXED_CHANNEL; // ペアリング信号を受けたch
static volatile uint8_t pear_sts = 0; // 0:未接続, 1:受信済, 2:登録完了
static uint8_t active_channel = RC24_FIXED_CHANNEL;
static volatile int send_fail_count = 0; // 連続送信失敗回数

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

// hello（コントローラーリセット後の復旧用。識別子 "RC2H"）
struct __attribute__((packed)) HELLO_MSG {
  char id[4];
  uint8_t ctr_mac[6];
} hello_msg;

static bool is_ccpd_mode = false;
static int vol1_center = 2048;

//==============================================
// 空きチャンネル自動選択関数
// 候補ch（1/3/6/8/11）について、周囲のアクセスポイントの強さと
// チャンネル距離の両方で干渉スコアを計算し、最も小さいchを選ぶ。
// 隣接chは周波数が重なるため、距離が近いほど重みを大きくする。
//==============================================
uint8_t selectBestChannel() {
#if !RC24_USE_CHANNEL_SCAN
  Serial.printf("Channel mode: FIXED CH%d\n", RC24_FIXED_CHANNEL);
  return RC24_FIXED_CHANNEL;
#else
  Serial.println("Channel mode: SCAN (candidates 1/3/6/8/11)");
  int n = WiFi.scanNetworks(false, true); // 同期スキャン・隠しSSID含む
  long score[NUM_CHANNELS] = {0};

  // チャンネル距離ごとの重み（距離0=同chが最も重い）
  static const int weight[] = {16, 8, 4, 2, 1}; // 距離0,1,2,3,4

  for (int i = 0; i < n; i++) {
    int ap_ch = WiFi.channel(i);
    int rssi = WiFi.RSSI(i); // 例: -40(強) 〜 -90(弱)
    int strength = 100 + rssi;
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

// チャンネル設定（戻り値を確認し、失敗をシリアルへ表示する）
bool setWifiChannel(uint8_t ch) {
  esp_err_t err = esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  if (err != ESP_OK) {
    Serial.printf("esp_wifi_set_channel(%d) ERROR: %d\n", ch, (int)err);
    return false;
  }
  return true;
}

//==============================================
// 送信・受信コールバック関数 (Arduino ESP32コア v3.x 対応)
//==============================================
void send_cb(const wifi_tx_info_t *info, esp_now_send_status_t status) {
  // 負論理LED: 送信成功で点灯(LOW)、失敗で消灯(HIGH)
  // 未ペア時は点滅表示を上書きしない (hello放送の送信結果で点灯に変わるバグ修正)
  if (pear_sts == 2) {
    digitalWrite(LED_STS, (status == ESP_NOW_SEND_SUCCESS) ? LOW : HIGH);
  }
  if (status == ESP_NOW_SEND_SUCCESS) {
    send_fail_count = 0;
  } else if (send_fail_count < 255) {
    send_fail_count++;
  }
}

void recv_cb(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len) {
  if (len != sizeof(recv_msg)) return;

  memcpy(&recv_msg, data, sizeof(recv_msg));
  if (memcmp(recv_msg.id, "RC24", 4) != 0) return;

  if (pear_sts == 0) {
    // 近接判定: 弱く聞こえた車体は対象にせず、近づくまで探索を続ける
    if (recv_info == nullptr || recv_info->rx_ctrl == nullptr ||
        recv_info->rx_ctrl->rssi < RC24_PAIR_RSSI_MIN) return;
    memcpy(bdy_mac, recv_msg.bdy_mac, 6);
    recv_channel = active_channel; // 受信した時点のchを記録する
    pear_sts = 1;
  }
}

//==============================================
// 初期設定
//==============================================
void setup(void) {
  Serial.begin(115200);
  Serial.printf("\n--- RC24 CTR (%s UNIFIED) START %s ---\n", ESP.getChipModel(), RC24_FW_VERSION);

  // ピン初期化
  pinMode(LED_STS, OUTPUT);
  digitalWrite(LED_STS, HIGH); // 負論理：消灯

  pinMode(SW_FWD, INPUT_PULLUP);
  pinMode(SW_BAK, INPUT_PULLUP);
  pinMode(SW_LFT, INPUT_PULLUP);
  pinMode(SW_RGT, INPUT_PULLUP);
  pinMode(SW_TRB, INPUT_PULLUP);
  pinMode(SW_MODE, INPUT_PULLUP);
  pinMode(SW_GPOUT, INPUT_PULLUP);

  // 未使用・ストラップピンの保護（16番ピン IO2 はC3用に外付け10kΩプルアップ推奨）
  pinMode(1, INPUT_PULLUP); // 17番ピン: IO1
  pinMode(2, INPUT_PULLUP); // 16番ピン: IO2

  // ADC設定 (12bit: 0〜4095, 11dbで約0〜2.5V測定可能 / 3.3V直結時は上限4095に飽和)
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  // 起動直後に18番ピン(IO0)の電圧を8回平均で読み、CCPデジプロ / フルアクションを自動判別
  // CCP時: ボリューム中点電圧(約1.15V)が読め、その値を中立校正値とする
  // FULL時: ボリューム未接続のため47kΩプルアップでADC上限付近となり、フルアクションと判別する
  // ※起動時はスティックを中立に保つこと
  delay(50);
  long adc_sum = 0;
  for (int i = 0; i < 8; i++) {
    adc_sum += analogRead(VOL1);
    delay(2);
  }
  int r = (int)(adc_sum / 8);
  if (r > 500 && r < 3500) {
    is_ccpd_mode = true;
    vol1_center = r;
    Serial.printf("Mode: CCPD (Center ADC = %d)\n", vol1_center);
  } else {
    is_ccpd_mode = false;
    Serial.printf("Mode: FULL ACTION (ADC = %d)\n", r);
  }

  // Wi-Fi 初期化 & ベストチャンネル自動決定
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  active_channel = selectBestChannel();
  setWifiChannel(active_channel);

  // ESP-NOW 初期化
  if (esp_now_init() != ESP_OK) {
    Serial.println("esp_now_init ERROR");
    ESP.restart();
  }
  esp_now_register_send_cb(send_cb);
  esp_now_register_recv_cb(recv_cb);

  // hello放送用のブロードキャストピアと自MAC
  esp_now_peer_info_t bcast_info = {};
  memcpy(bcast_info.peer_addr, BCAST_MAC, 6);
  bcast_info.channel = 0;
  bcast_info.encrypt = false;
  esp_now_add_peer(&bcast_info);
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
  //    起動直後は選んだchで車体の放送を待つ（車体が候補chを巡回してくる）。
  //    一定時間待っても放送が無ければ、コントローラーだけリセットして車体が相手固定を
  //    保持している場合とみなし、候補chを巡回してhelloを放送する。
  //    固定済み相手とMACが一致した車体だけが返信するので、当初のペアへ復旧できる。
  if (pear_sts == 0) {
    static uint8_t blink = 0;
    static unsigned long unpaired_since = 0;
    static unsigned long last_hop = 0;
    static uint8_t search_idx = 0;
    unsigned long now = millis();
    if (unpaired_since == 0) unpaired_since = now;
    digitalWrite(LED_STS, ((blink++ / 5) % 2 == 0) ? LOW : HIGH);
    if (now - unpaired_since >= HELLO_SEARCH_DELAY_MS) {
#if RC24_USE_CHANNEL_SCAN
      if (now - last_hop >= HELLO_DWELL_MS) {
        last_hop = now;
        active_channel = SCAN_CHANNELS[search_idx];
        search_idx = (search_idx + 1) % NUM_CHANNELS;
        setWifiChannel(active_channel);
      }
#endif
      esp_now_send(BCAST_MAC, (uint8_t *)&hello_msg, sizeof(hello_msg));
    }
    return;
  }

  // 2. 車体MACアドレスの登録（1回のみ実行）
  if (pear_sts == 1) {
    esp_now_peer_info_t peer_info = {};
    memcpy(peer_info.peer_addr, bdy_mac, 6);
    active_channel = recv_channel;
    peer_info.channel = active_channel;
    peer_info.encrypt = false;

    if (esp_now_add_peer(&peer_info) == ESP_OK) {
      send_fail_count = 0;
      pear_sts = 2;
      Serial.printf("Pairing Complete! (CH%d)\n", active_channel);
    }
  }

  // 3. 前後進の設定
  if (!is_ccpd_mode) {
    // フルアクション制御
    if (!digitalRead(SW_FWD))      send_msg.drv = 224;
    else if (!digitalRead(SW_BAK)) send_msg.drv = 32;
    else                           send_msg.drv = 128;
  } else {
    // CCPデジプロ制御（2.2kΩ分圧＋トイラジコン狭角スティック最適化、REV5）
    // 4回平均でノイズを抑え、中心不感帯を超えた分だけを比例計算する。
    // 不感帯の境界で出力が跳ばず、狭い操作角度でも滑らかにフル出力へ届く。
    int adc_sum = 0;
    for (int i = 0; i < 4; i++) {
      adc_sum += analogRead(VOL1);
    }
    int diff = (adc_sum / 4) - vol1_center;

    if (abs(diff) < VR_DEADZONE) {
      send_msg.drv = 128; // 中心不感帯（ニュートラル）
    } else {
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

  // 6. 汎用プッシュボタンの設定（モーメンタリ / トグル切替）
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

  // 8. 送信失敗が続いても相手MACは書き替えず、元の車体への送信を続ける
  //    （Dr.大泉氏の助言）。車体だけリセットした場合は、車体が放送を再開し
  //    巡回chが一致した時点で操縦データを受けて同じコントローラーを再固定する。
}
