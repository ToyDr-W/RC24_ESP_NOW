// 【Status: Beta / 検証版】ESP32-C3 / ESP8684(C2) 共通・統一ピン配列版
// Original Base Project: 名張市つつじが丘おもちゃ病院 院長 Dr.大泉 (RC24)
// Modified & Unified by ToyDr-W [RC24_ESP32C3_C2_BDY]
// 機能: 1ファイル両対応・chスキャン(1/3/6/8/11ch)／固定CH3選択・初動底上げ・PWMソフトスタート・2段階電圧監視・貫通電流防止
// v1.1.1-beta.1確認点: GitHub公開版v1.1.0-beta.4(ESP32C3_BDY_REV2 / ESP8684_BDY)と照合。
//   初動底上げ(PWM_MIN)・ソフトスタート・2段階電圧監視・相手固定は統合版に既に実装済みのため、車体側の動作変更はない（版数と注記のみ更新）。
//   ESP8684版に無いPWM_MINはESP32C3改訂2版側の仕様を正として維持する。
//   緊急停止時（ローバッテリー限界・無通信タイムアウト）は、Dr.大泉氏の助言により
//   ledcDetach()でPWMを即時切り離してLOW固定する方式を取り込んだ（通常の中立・
//   逆転時は従来どおりledcWrite(0)）。将来のHブリッジ過電流保護への布石である。
// v1.1.1-beta.2変更点: Dr.大泉氏の助言により、無通信でも相手MACを書き替えず
//   元の相手からの通信回復を待つ方式へ変更（従来の無通信3秒で固定解除・再探索を廃止）。
//   コントローラー側だけリセットした場合は、コントローラー側からのhello放送に、
//   固定済み相手とMACが一致した車体だけが自MACを返信して当初のペアへ復旧する。
// v1.1.1-beta.3変更点: 電源方針変更（電池電圧に幅を持たせ、部品選定は別紙
//   「推奨部品セット選定表」を参照）に合わせ、冒頭コメントの旧表記
//   「電池電圧の上限は6Vまで」を選定表方式へ修正。動作変更なし（コメントのみ）。
//   電源コンデンサはC1=470μF、C2=220μFに固定（回路図・選定表と統一）。
// 【基板設計上の注意】
// ・両モジュールとも19ピン。9番ピンと19番ピンはGNDであり、19番GNDも基板で確実に接続すること。
// ・13番ピン(C3:IO18 / C2:NC)と14番ピン(C3:IO19 / C2:IO18)は共通基板では開放する。
// ・ストラップピンはスケッチ開始前に判定されるため、内部プルアップ設定では代替できない場合がある。
//   EN・IO2・IO8は外部回路で起動時レベルを保証すること。IO9は内部弱プルアップがあるが、
//   配線が長い場合やノイズが懸念される場合は外部プルアップを推奨する。
// ・車体側出力は、接続先ドライバ側でOFFレベルが保証される場合に限り外部プルダウンを省略できる。

#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>

#define RC24_FW_VERSION "v1.1.1-beta.3"  // 統合版（旧作業名: 統合版REV5）

//==============================================
// アプリケーション設定値
//==============================================
#define RCV_TMR         200   // 無通信監視時間[ms]
#define PWM_FREQ        400   // PWM周波数[Hz]
#define PWM_RES         9     // PWM分解能[bit] (0〜511)
#define PWM_MIN         120   // モーターが動き始める最小PWM値 (0〜511の間で実機調整 / 0で無効)
#define SOFT_STEP       35    // ソフトスタートの1受信周期(50ms)あたりの最大PWM増加量

// ローバッテリー監視設定（18番ピン IO0 / ADC1_CH0 使用・分圧比 1/3）
// 主目的はリチウムイオン電池の過放電防止と交換時期のLED表示である。
// ※電池電圧に応じた部品選定は、別紙「推奨部品セット選定表」を参照すること。
//   CH213Kや662K/AP7333系LDOは耐圧6.0V級のため、6.0Vを超える電池では
//   選定表に従って高耐圧レギュレータ等を選ぶこと。
// ※ 電圧監視回路（20kΩ+10kΩ分圧）を実装しない場合は ENABLE_VBAT_MON を 0 に設定
#define ENABLE_VBAT_MON 1     // 1:電池電圧監視を有効, 0:無効（常時正常扱い）
#define PIN_VBAT        0     // 18番ピン: IO0 (GPIO0 / ADC1_CH0)
#define VDIV_RATIO      3.0   // 分圧比 ((20kΩ + 10kΩ) / 10kΩ = 3.0)
#define VOLT_WARN       3.50  // 出力50%制限を開始する電圧 [V] (乾電池3本4.5V仕様は 3.40)
#define VOLT_STOP       3.25  // 強制全停止する限界電圧 [V] (乾電池3本4.5V仕様は 3.10)

//==============================================
// チャンネル方式の選択（車体側・コントローラー側で必ず同じ設定にすること）
// 1: chスキャン方式（初期値） コントローラーが候補から最適chを選び、
//    車体はペアリング待ちの間、候補chを巡回してMACアドレスをブロードキャストする
// 0: 固定チャンネル方式 両者とも RC24_FIXED_CHANNEL を使用する
//==============================================
#define RC24_USE_CHANNEL_SCAN  1
#define RC24_FIXED_CHANNEL     3
#define PAIR_DWELL_MS          70    // スキャン方式で1chに滞在する時間[ms]（送信周期50msより長くする）

const uint8_t SCAN_CHANNELS[] = {1, 3, 6, 8, 11};
const uint8_t NUM_CHANNELS = sizeof(SCAN_CHANNELS) / sizeof(SCAN_CHANNELS[0]);

//==============================================
// ポート割当て (ESP32-C3-WROOM-02 / ESP8684-WROOM-02C 完全共通配置)
// ※ 13番ピン(C2でNC)および14番ピンは不使用とし、両チップでGPIO番号を完全統一
//==============================================
#define LED_STS         8     // 7番ピン : IO8  (通信状態表示・負論理 / 外部10kΩプルアップ必須)
#define OUT_FWD         4     // 3番ピン : IO4  (前進駆動 PWM正論理)
#define OUT_BAK         5     // 4番ピン : IO5  (後進駆動 PWM正論理)
#define OUT_LFT         10    // 10番ピン: IO10 (左折駆動 正論理)
#define OUT_RGT         7     // 6番ピン : IO7  (右折駆動 正論理)
#define OUT_TRB         6     // 5番ピン : IO6  (ターボ駆動 正論理 / 3.3kΩプルダウン推奨)
#define OUT_GPOUT       3     // 15番ピン: IO3  (汎用駆動 正論理 / 13番ピンから移設し共通化)
#define PIN_BOOT        9     // 8番ピン : IO9  (書き込みモード兼用・内部プルアップ)

// 【起動時HIGH必須】2番ピン EN : チップ有効化入力。外部10kΩで3.3Vへプルアップし、開放禁止。
//                                  リセット時はGNDへ短絡する。内部プルでは代替できない。
// 【起動時HIGH必須】16番ピン IO2: 未使用。外部10kΩで3.3Vへプルアップする。
//                                  ESP32-C3ではストラップピン、ESP8684(C2)では通常ピン。
// 【起動時HIGH必須】7番ピン IO8 : LED_STS（通信状態表示・負論理、LOWで点灯）。
//                                  LEDと抵抗で3.3Vへ接続するとともに、外部10kΩで別途プルアップする。
//                                  書き込み時もHIGHを維持すること。
// 【起動時HIGH必須】8番ピン IO9 : PIN_BOOT（書き込みモード兼用）。
//                                  通常時は開放し内部弱プルアップでHIGHを保つ。配線が長い場合や
//                                  ノイズが懸念される場合は外部10kΩプルアップを推奨する。
//                                  書き込み時のみGNDへ接地し、通常起動時は接地しないこと。
//==============================================
// 大域変数・通信構造体
//==============================================
static uint8_t BCAST_MAC[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
static uint8_t bdy_mac[6];

struct __attribute__((packed)) RECV_MSG {
  uint8_t drv;    // 前後進 (0〜255, 中立128)
  uint8_t str;    // ステアリング (0〜255, 中立128)
  uint8_t trb;    // ターボ
  uint8_t gpout;  // 汎用出力
};

volatile RECV_MSG recv_msg_buf;
volatile bool new_data_received = false;
volatile int rcv_tmr = -1; // -1: 未ペアリング, 0: タイムアウト停止, >0: 正常受信中
volatile bool peer_locked = false;       // 相手コントローラーをRAM上だけで固定中か
volatile uint8_t locked_mac[6];          // 固定した相手MAC（電源を切れば消える）
volatile unsigned long last_recv_ms = 0; // 最後に有効データを受信した時刻

struct __attribute__((packed)) SEND_MSG {
  char id[4];         // 識別子 "RC24"
  uint8_t bdy_mac[6]; // 車体側MACアドレス
} send_msg;

// コントローラーからのhello（コントローラーリセット後の復旧用。識別子 "RC2H"）
struct __attribute__((packed)) HELLO_MSG {
  char id[4];
  uint8_t ctr_mac[6];
};
volatile bool hello_reply_pending = false;
volatile uint8_t hello_mac[6];

static unsigned long tmr;
static uint8_t ch_idx = 0;

// Hブリッジ貫通電流防止用の駆動履歴フラグ
static bool hist_fwd = false;
static bool hist_bak = false;
static bool hist_lft = false;
static bool hist_rgt = false;
static int current_pwm = 0;
static bool pwm_attached = false; // OUT_FWD/OUT_BAKがLEDCへ接続中か

// 電池監視用変数
static float vbat_filtered = 4.2;
static uint8_t bat_state = 0; // 0:正常, 1:電圧低下(出力50%＋ターボ禁止), 2:限界停止(ロック)
static unsigned long bat_tmr = 0;

//==============================================
// 電池電圧測定・状態判定関数
//==============================================
void checkBatteryVoltage(unsigned long now) {
#if ENABLE_VBAT_MON
  if (now - bat_tmr < 20) return;
  bat_tmr = now;

  uint32_t mv = analogReadMilliVolts(PIN_VBAT);
  float v_now = (mv / 1000.0) * VDIV_RATIO;
  vbat_filtered = (vbat_filtered * 0.90) + (v_now * 0.10);

  if (bat_state == 2) return;

  if (vbat_filtered < VOLT_STOP) {
    bat_state = 2;
    Serial.printf("BATTERY CRITICAL! (%.2fV) -> FORCE STOP\n", vbat_filtered);
  } else if (vbat_filtered < VOLT_WARN) {
    if (bat_state == 0) {
      Serial.printf("BATTERY LOW! (%.2fV) -> POWER LIMIT 50%%\n", vbat_filtered);
    }
    bat_state = 1;
  } else if (vbat_filtered > (VOLT_WARN + 0.15)) {
    bat_state = 0;
  }
#endif
}

//==============================================
// 全出力停止関数（駆動履歴もリセット）
//==============================================
void stopAllOutputs() {
  if (pwm_attached) {
    ledcWrite(OUT_FWD, 0);
    ledcWrite(OUT_BAK, 0);
  }
  digitalWrite(OUT_LFT, LOW);
  digitalWrite(OUT_RGT, LOW);
  digitalWrite(OUT_TRB, LOW);
  digitalWrite(OUT_GPOUT, LOW);

  current_pwm = 0;
  hist_fwd = false;
  hist_bak = false;
  hist_lft = false;
  hist_rgt = false;
}

//==============================================
// 緊急全停止（PWM即時切り離し）
// Dr.大泉氏の助言: ESP32-C3/C2では ledcDetach(pin) + digitalWrite(pin, LOW) で
// PWMを瞬時に止められる。コア3.xではpinMode()なしのdigitalWrite()が効かない
// 場合があるため、pinMode(OUTPUT)を挟む。通常の中立・逆転時は使わず、
// ローバッテリー限界停止と無通信タイムアウト時に限定する。
// 将来、HブリッジGND側の低抵抗（0.033Ω等）で過電流を検出する保護へ
// 拡張する際の停止手段としても使う想定である。
//==============================================
void hardStopOutputs() {
  if (pwm_attached) {
    ledcDetach(OUT_FWD);
    ledcDetach(OUT_BAK);
    pwm_attached = false;
  }
  pinMode(OUT_FWD, OUTPUT); digitalWrite(OUT_FWD, LOW);
  pinMode(OUT_BAK, OUTPUT); digitalWrite(OUT_BAK, LOW);
  digitalWrite(OUT_LFT, LOW);
  digitalWrite(OUT_RGT, LOW);
  digitalWrite(OUT_TRB, LOW);
  digitalWrite(OUT_GPOUT, LOW);
  current_pwm = 0;
  hist_fwd = false;
  hist_bak = false;
  hist_lft = false;
  hist_rgt = false;
}

// 緊急停止後に操縦データが再開したら、PWMを付け直す
void ensurePwmAttached() {
  if (pwm_attached) return;
  ledcAttach(OUT_FWD, PWM_FREQ, PWM_RES);
  ledcAttach(OUT_BAK, PWM_FREQ, PWM_RES);
  ledcWrite(OUT_FWD, 0);
  ledcWrite(OUT_BAK, 0);
  pwm_attached = true;
}

// helloへの返信（メインループから呼ぶ。コールバック内では送信しない）
void processHelloReply() {
  if (!hello_reply_pending) return;
  hello_reply_pending = false;
  uint8_t mac[6];
  memcpy(mac, (void *)hello_mac, 6);
  if (!esp_now_is_peer_exist(mac)) {
    esp_now_peer_info_t peer_info = {};
    memcpy(peer_info.peer_addr, mac, 6);
    peer_info.channel = 0; // 現在のチャンネル
    peer_info.encrypt = false;
    if (esp_now_add_peer(&peer_info) != ESP_OK) return;
  }
  memcpy(send_msg.id, "RC24", 4);
  memcpy(send_msg.bdy_mac, bdy_mac, 6);
  esp_now_send(mac, (uint8_t *)&send_msg, sizeof(send_msg));
  Serial.println("Hello reply sent to paired controller.");
}

//==============================================
// 受信コールバック関数 (Arduino ESP32コア v3.x 対応)
//==============================================
void recv_cb(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len) {
  if (recv_info == nullptr || recv_info->src_addr == nullptr) return;

  // hello受信: 固定済みの相手とMACが一致した場合だけ返信を予約する。
  // 別の車体の相手からのhelloには応答しないため、複数台でも当初のペアにだけ復旧する。
  if (len == sizeof(HELLO_MSG) && memcmp(data, "RC2H", 4) == 0) {
    if (peer_locked && memcmp((void *)locked_mac, recv_info->src_addr, 6) == 0) {
      memcpy((void *)hello_mac, recv_info->src_addr, 6);
      hello_reply_pending = true;
    }
    return;
  }
  if (len != sizeof(RECV_MSG)) return;

  // 最初に操縦データを送ってきたコントローラーだけを相手として固定する。
  // 固定中は他のコントローラーからのデータを無視する（混信・誤操作防止）。
  if (!peer_locked) {
    memcpy((void *)locked_mac, recv_info->src_addr, 6);
    peer_locked = true;
  } else if (memcmp((void *)locked_mac, recv_info->src_addr, 6) != 0) {
    return;
  }

  memcpy((void *)&recv_msg_buf, data, sizeof(RECV_MSG));
  rcv_tmr = RCV_TMR;
  last_recv_ms = millis();
  new_data_received = true;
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
// 初期設定
//==============================================
void setup(void) {
  Serial.begin(115200);
  Serial.printf("\n--- RC24 BDY (%s UNIFIED) START %s ---\n", ESP.getChipModel(), RC24_FW_VERSION);

  pinMode(LED_STS, OUTPUT);
  digitalWrite(LED_STS, HIGH); // 負論理：消灯

  pinMode(OUT_LFT, OUTPUT);   digitalWrite(OUT_LFT, LOW);
  pinMode(OUT_RGT, OUTPUT);   digitalWrite(OUT_RGT, LOW);
  pinMode(OUT_TRB, OUTPUT);   digitalWrite(OUT_TRB, LOW);
  pinMode(OUT_GPOUT, OUTPUT); digitalWrite(OUT_GPOUT, LOW);

  ledcAttach(OUT_FWD, PWM_FREQ, PWM_RES);
  ledcAttach(OUT_BAK, PWM_FREQ, PWM_RES);
  pwm_attached = true;
  stopAllOutputs();

  // 未使用・ストラップピンの保護（16番ピン IO2 はC3用に外付け10kΩプルアップ推奨）
  pinMode(PIN_BOOT, INPUT_PULLUP); // 8番ピン : IO9
  pinMode(1, INPUT_PULLUP);        // 17番ピン: IO1
  pinMode(2, INPUT_PULLUP);        // 16番ピン: IO2

#if ENABLE_VBAT_MON
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  delay(50);
  uint32_t mv_sum = 0;
  for (int i = 0; i < 4; i++) {
    mv_sum += analogReadMilliVolts(PIN_VBAT);
    delay(5);
  }
  vbat_filtered = ((mv_sum / 4.0) / 1000.0) * VDIV_RATIO;
  Serial.printf("Initial Battery Voltage: %.2fV\n", vbat_filtered);
#else
  pinMode(PIN_VBAT, INPUT_PULLUP);
  Serial.println("Battery Monitor: DISABLED");
#endif

  WiFi.mode(WIFI_STA);
  WiFi.macAddress(bdy_mac);
  WiFi.disconnect();
#if RC24_USE_CHANNEL_SCAN
  setWifiChannel(SCAN_CHANNELS[0]);
  Serial.println("Channel mode: SCAN (candidates 1/3/6/8/11)");
#else
  setWifiChannel(RC24_FIXED_CHANNEL);
  Serial.printf("Channel mode: FIXED CH%d\n", RC24_FIXED_CHANNEL);
#endif

  if (esp_now_init() != ESP_OK) {
    Serial.println("esp_now_init ERROR");
    ESP.restart();
  }

  esp_now_peer_info_t peer_info = {};
  memcpy(peer_info.peer_addr, BCAST_MAC, 6);
  peer_info.channel = 0;
  peer_info.encrypt = false;
  esp_now_add_peer(&peer_info);

  esp_now_register_recv_cb(recv_cb);
  tmr = millis();
  Serial.println("Setup OK. Waiting for Controller...");
}
//==============================================
// メインループ
//==============================================
void loop(void) {
  unsigned long now = millis();
  unsigned long elapsed = now - tmr;
  tmr = now;

  // 常に電池電圧を監視
  checkBatteryVoltage(now);

  // コントローラーリセット後のhelloへ返信する（固定済み相手の場合のみ予約される）
  processHelloReply();

  // 0. ローバッテリー限界停止（最優先の安全保護）
  if (bat_state == 2) {
    hardStopOutputs();
    digitalWrite(LED_STS, ((now / 100) % 2 == 0) ? LOW : HIGH);
    return;
  }

  // 1. ペアリング待機中
  //    スキャン方式: 候補ch（1/3/6/8/11）を巡回しながらMACをブロードキャスト
  //    固定方式    : RC24_FIXED_CHANNEL でMACをブロードキャスト
  if (rcv_tmr < 0) {
#if RC24_USE_CHANNEL_SCAN
    uint8_t target_ch = SCAN_CHANNELS[ch_idx];
    setWifiChannel(target_ch);
#else
    setWifiChannel(RC24_FIXED_CHANNEL);
#endif

    memcpy(send_msg.id, "RC24", 4);
    memcpy(send_msg.bdy_mac, bdy_mac, 6);
    esp_now_send(BCAST_MAC, (uint8_t *)&send_msg, sizeof(send_msg));

#if RC24_USE_CHANNEL_SCAN
    digitalWrite(LED_STS, (ch_idx % 2 == 0) ? LOW : HIGH);
    ch_idx = (ch_idx + 1) % NUM_CHANNELS;
    delay(PAIR_DWELL_MS);
#else
    digitalWrite(LED_STS, ((now / 250) % 2 == 0) ? LOW : HIGH);
    delay(50);
#endif
    return;
  }

  // 2. 無通信タイムアウト（安全全停止）
  if (rcv_tmr == 0) {
    hardStopOutputs();
    digitalWrite(LED_STS, HIGH); // 消灯
    new_data_received = false;

    // 相手MACは書き替えず、元のコントローラーからの通信回復を待つ（Dr.大泉氏の助言）。
    // 複数台運用時に、通信遮断をきっかけに別の個体とペアになることを防ぐ。
    // コントローラーだけリセットした場合はhello返信で当初のペアへ復旧する。
    return;
  }

  // 3. 操縦データ受信時の駆動処理
  if (new_data_received) {
    ensurePwmAttached();
    noInterrupts();
    RECV_MSG msg;
    msg.drv = recv_msg_buf.drv;
    msg.str = recv_msg_buf.str;
    msg.trb = recv_msg_buf.trb;
    msg.gpout = recv_msg_buf.gpout;
    new_data_received = false;
    interrupts();

    // ステータスLED表示（正常時は点灯、電圧低下時は0.5秒間隔で点滅）
    if (bat_state == 1) {
      digitalWrite(LED_STS, ((now / 500) % 2 == 0) ? LOW : HIGH);
    } else {
      digitalWrite(LED_STS, LOW);
    }

    // --- 前後進（Hブリッジ貫通電流防止 ＋ 初動底上げ ＋ ソフトスタート） ---
    int drv = msg.drv;
    int target_pwm = 0;

    if (drv > 131) {
      target_pwm = map(drv, 132, 255, PWM_MIN, 511);
      if (target_pwm > 511) target_pwm = 511;
    } else if (drv < 125) {
      target_pwm = -map(125 - drv, 1, 125, PWM_MIN, 511);
      if (target_pwm < -511) target_pwm = -511;
    }

    if (bat_state == 1 && target_pwm != 0) {
      target_pwm = target_pwm / 2;
      if (target_pwm > 0 && target_pwm < PWM_MIN) target_pwm = PWM_MIN;
      if (target_pwm < 0 && target_pwm > -PWM_MIN) target_pwm = -PWM_MIN;
    }

    if (target_pwm > 0) {
      ledcWrite(OUT_BAK, 0);
      if (!hist_bak) {
        if (current_pwm < PWM_MIN) current_pwm = PWM_MIN;
        else {
          current_pwm += SOFT_STEP;
          if (current_pwm > target_pwm) current_pwm = target_pwm;
        }
        ledcWrite(OUT_FWD, current_pwm);
        hist_fwd = true;
      } else {
        ledcWrite(OUT_FWD, 0);
        current_pwm = 0;
        hist_fwd = false;
      }
      hist_bak = false;

    } else if (target_pwm < 0) {
      ledcWrite(OUT_FWD, 0);
      if (!hist_fwd) {
        if (current_pwm > -PWM_MIN) current_pwm = -PWM_MIN;
        else {
          current_pwm -= SOFT_STEP;
          if (current_pwm < target_pwm) current_pwm = target_pwm;
        }
        ledcWrite(OUT_BAK, -current_pwm);
        hist_bak = true;
      } else {
        ledcWrite(OUT_BAK, 0);
        current_pwm = 0;
        hist_bak = false;
      }
      hist_fwd = false;

    } else {
      ledcWrite(OUT_FWD, 0);
      ledcWrite(OUT_BAK, 0);
      current_pwm = 0;
      hist_fwd = false;
      hist_bak = false;
    }

    // --- 右左折（Hブリッジ貫通電流防止：逆転時1周期ニュートラル挿入） ---
    if (msg.str > 200) {
      digitalWrite(OUT_RGT, LOW);
      if (!hist_rgt) {
        digitalWrite(OUT_LFT, HIGH);
        hist_lft = true;
      } else {
        digitalWrite(OUT_LFT, LOW);
        hist_lft = false;
      }
      hist_rgt = false;

    } else if (msg.str < 50) {
      digitalWrite(OUT_LFT, LOW);
      if (!hist_lft) {
        digitalWrite(OUT_RGT, HIGH);
        hist_rgt = true;
      } else {
        digitalWrite(OUT_RGT, LOW);
        hist_rgt = false;
      }
      hist_lft = false;

    } else {
      digitalWrite(OUT_LFT, LOW);
      digitalWrite(OUT_RGT, LOW);
      hist_lft = false;
      hist_rgt = false;
    }

    // --- ターボ・汎用出力 ---
    if (bat_state == 1) {
      digitalWrite(OUT_TRB, LOW);
    } else {
      if (msg.trb > 200) digitalWrite(OUT_TRB, HIGH);
      else if (msg.trb < 50) digitalWrite(OUT_TRB, LOW);
    }

    if (msg.gpout > 200) digitalWrite(OUT_GPOUT, HIGH);
    else if (msg.gpout < 50) digitalWrite(OUT_GPOUT, LOW);
  }

  // 受信監視タイマー減算
  if (rcv_tmr > 0) {
    rcv_tmr -= elapsed;
    if (rcv_tmr < 0) rcv_tmr = 0;
  }
}
