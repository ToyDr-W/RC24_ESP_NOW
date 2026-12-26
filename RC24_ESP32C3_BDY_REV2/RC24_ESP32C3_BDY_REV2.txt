// 【Status: Beta / 検証版】コンパイル確認済・実機フィールドテスト中
// ※安定稼働実績のある従来版は「RC24NOW（ESP02版）」をご利用ください。

// Original Base Project: 名張市つつじが丘おもちゃ病院 院長 Dr.大泉 (Google Drive公開版 RC24)
// Modified & Ported by ToyDr-W for ESP32-C3-WROOM-02 [RC24_ESP32C3_BDY_REV2]
// 継承・拡張: 相手MAC固定＆3秒自動解除・Hブリッジ貫通電流防止を継承し、Li-ion電池2段階電圧監視・初動底上げ・PWMソフトスタート・1/6/11ch自動追従を追加

#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>

//==============================================
// アプリケーション設定値
//==============================================
#define RCV_TMR       200   // 無通信安全停止時間 [ms]
#define UNPAIR_TMR    3000  // 無通信による相手固定解除（再ペアリング待機復帰）時間 [ms]
#define PWM_FREQ      400   // PWM周波数 [Hz]
#define PWM_RES       9     // PWM分解能 [bit] (0〜511)
#define PWM_MIN       120   // モーターが動き始める最小PWM値 (0〜511の間で実機調整 / 0で無効)
#define SOFT_STEP     35    // ソフトスタートの1受信周期(50ms)あたりの最大PWM増加量

// ローバッテリー監視設定（18番ピン GPIO0 / ADC1_CH0 使用・分圧比 1/3）
// ※ 3.7V リチウムイオン1セル仕様: WARN=3.50, STOP=3.25
// ※ 乾電池3本(4.5V)仕様の場合は WARN=3.40, STOP=3.10 に変更
#define PIN_VBAT      0     // 18番ピン: IO0 (GPIO0 / ADC1_CH0)
#define VDIV_RATIO    3.0   // 分圧比 ((20kΩ + 10kΩ) / 10kΩ = 3.0)
#define VOLT_WARN     3.50  // 出力50%制限を開始する電圧（急激な電圧降下の予兆）[V]
#define VOLT_STOP     3.25  // 強制全停止する限界電圧（保護回路が突然切れる前に安全停止）[V]

// スキャン対象チャンネル（送信機側の1/6/11ch自動選択に追従）
const uint8_t SCAN_CHANNELS[] = {1, 6, 11};
const uint8_t NUM_CHANNELS = 3;

//==============================================
// ポート割当て (ESP32-C3-WROOM-02 正規19ピン安全配置)
//==============================================
#define LED_STS       8     // 7番ピン : IO8  (通信状態表示・負論理 / 外部10kΩプルアップ必須)
#define OUT_FWD       4     // 3番ピン : IO4  (前進駆動 PWM正論理)
#define OUT_BAK       5     // 4番ピン : IO5  (後進駆動 PWM正論理)
#define OUT_LFT       10    // 10番ピン: IO10 (左折駆動 正論理)
#define OUT_RGT       7     // 6番ピン : IO7  (右折駆動 正論理)
#define OUT_TRB       6     // 5番ピン : IO6  (ターボ駆動 正論理)
#define OUT_GPOUT     18    // 13番ピン: IO18 (汎用駆動 正論理)
#define PIN_BOOT      9     // 8番ピン : IO9  (書き込みモード兼用・内部プルアップ)

//==============================================
// 大域変数・通信構造体
//==============================================
static uint8_t BCAST_MAC[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
static uint8_t bdy_mac[6];
static uint8_t ctrl_mac[6]; // ペアリングした送信機のMACアドレス（RAM上のみ保持）

struct __attribute__((packed)) RECV_MSG {
  uint8_t drv;    // 前後進 (0〜255, 中立128)
  uint8_t str;    // ステアリング (0〜255, 中立128)
  uint8_t trb;    // ターボ
  uint8_t gpout;  // プッシュボタン制御値
};

// Wi-Fi受信タスクとメインループで共有するため volatile 指定
volatile RECV_MSG recv_msg_buf;
volatile bool new_data_received = false;
volatile bool is_paired = false;          // true: 相手MAC固定済み, false: ブロードキャスト待機中
volatile unsigned long last_recv_ms = 0;  // 最後に有効パケットを受信した時刻 [ms]

struct __attribute__((packed)) SEND_MSG {
  char id[4];         // 識別子 "RC24"
  uint8_t bdy_mac[6]; // 車体側MACアドレス
} send_msg;

static uint8_t ch_idx = 0;
static unsigned long bcast_tmr = 0;

// Hブリッジ貫通電流防止用の駆動履歴フラグ
static bool hist_fwd = false;
static bool hist_bak = false;
static bool hist_lft = false;
static bool hist_rgt = false;
static int current_pwm = 0;

// 電池監視用変数
static float vbat_filtered = 4.2; // 移動平均後の電池電圧 [V]
static uint8_t bat_state = 0;     // 0:正常, 1:電圧低下(出力50%＋ターボ禁止), 2:限界停止(ロック)
static unsigned long bat_tmr = 0;

//==============================================
// 電池電圧測定・状態判定関数
//==============================================
void checkBatteryVoltage(unsigned long now) {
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
}

//==============================================
// 全出力停止関数（駆動履歴もリセット）
//==============================================
void stopAllOutputs() {
  ledcWrite(OUT_FWD, 0);
  ledcWrite(OUT_BAK, 0);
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
// 受信コールバック関数 (Arduino ESP32コア v3.x 対応)
// 設計思想: 最初に受信した送信機MACをRAM上で固定し、以後は他の送信機を無視する
//==============================================
void recv_cb(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len) {
  if (len != sizeof(RECV_MSG)) return;

  if (!is_paired) {
    // 未ペアリング状態: 最初に操縦データを送ってきたコントローラーを相手としてRAMに固定
    memcpy(ctrl_mac, recv_info->src_addr, 6);
    is_paired = true;
  } else {
    // ペアリング済み状態: 固定した相手以外のコントローラーからのパケットはすべて無視
    if (memcmp(recv_info->src_addr, ctrl_mac, 6) != 0) {
      return;
    }
  }

  memcpy((void *)&recv_msg_buf, data, sizeof(RECV_MSG));
  last_recv_ms = millis();
  new_data_received = true;
}

//==============================================
// 初期設定
//==============================================
void setup(void) {
  Serial.begin(115200);
  Serial.println("\n--- RC24 BODY (ESP32-C3 EVO) START ---");

  pinMode(LED_STS, OUTPUT);
  digitalWrite(LED_STS, HIGH); // 負論理：消灯

  pinMode(OUT_LFT, OUTPUT);   digitalWrite(OUT_LFT, LOW);
  pinMode(OUT_RGT, OUTPUT);   digitalWrite(OUT_RGT, LOW);
  pinMode(OUT_TRB, OUTPUT);   digitalWrite(OUT_TRB, LOW);
  pinMode(OUT_GPOUT, OUTPUT); digitalWrite(OUT_GPOUT, LOW);

  ledcAttach(OUT_FWD, PWM_FREQ, PWM_RES);
  ledcAttach(OUT_BAK, PWM_FREQ, PWM_RES);
  stopAllOutputs();

  // 未使用・ストラップピンの保護設定（16番ピン GPIO2 は外付け10kΩで3.3Vへプルアップ必須）
  pinMode(PIN_BOOT, INPUT_PULLUP); // 8番ピン : IO9
  pinMode(1, INPUT_PULLUP);        // 17番ピン: IO1
  pinMode(2, INPUT_PULLUP);        // 16番ピン: IO2 (ストラップピン)
  pinMode(3, INPUT_PULLUP);        // 15番ピン: IO3
  pinMode(19, INPUT_PULLUP);       // 14番ピン: IO19

  // ADC設定（18番ピン GPIO0 を電池電圧監視に使用）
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

  WiFi.mode(WIFI_STA);
  WiFi.macAddress(bdy_mac);
  WiFi.disconnect();
  esp_wifi_set_channel(SCAN_CHANNELS[0], WIFI_SECOND_CHAN_NONE);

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
  Serial.println("Setup OK. Broadcasting MAC for Pairing...");
}
//==============================================
// メインループ
//==============================================
void loop(void) {
  unsigned long now = millis();

  // 常に電池電圧を監視
  checkBatteryVoltage(now);

  // 0. ローバッテリー限界停止（最優先の安全保護）
  if (bat_state == 2) {
    stopAllOutputs();
    digitalWrite(LED_STS, ((now / 100) % 2 == 0) ? LOW : HIGH);
    return;
  }

  // 1. 未ペアリング状態：1ch -> 6ch -> 11ch を巡回しながら自身のMACをブロードキャスト送信
  if (!is_paired) {
    if (now - bcast_tmr >= 40) {
      bcast_tmr = now;
      uint8_t target_ch = SCAN_CHANNELS[ch_idx];
      esp_wifi_set_channel(target_ch, WIFI_SECOND_CHAN_NONE);

      memcpy(send_msg.id, "RC24", 4);
      memcpy(send_msg.bdy_mac, bdy_mac, 6);
      esp_now_send(BCAST_MAC, (uint8_t *)&send_msg, sizeof(send_msg));

      digitalWrite(LED_STS, (ch_idx % 2 == 0) ? LOW : HIGH);
      ch_idx = (ch_idx + 1) % NUM_CHANNELS;
    }
    return;
  }

  // 2. ペアリング済み状態の無通信監視（割り込み競合防止のため安全に時刻を取得）
  noInterrupts();
  unsigned long elapsed_since_recv = now - last_recv_ms;
  interrupts();

  // 2-A. 数秒間(3000ms)無通信が続いた場合：相手固定を解除し、再びブロードキャスト待機へ戻る
  if (elapsed_since_recv >= UNPAIR_TMR) {
    stopAllOutputs();
    noInterrupts();
    is_paired = false;
    new_data_received = false;
    interrupts();
    Serial.println("Unpaired due to 3s timeout. Returning to Broadcast...");
    return;
  }

  // 2-B. 200ms無通信の場合：安全全停止（ただし相手MAC固定は維持し復帰を待つ）
  if (elapsed_since_recv >= RCV_TMR) {
    stopAllOutputs();
    digitalWrite(LED_STS, HIGH); // 消灯
    new_data_received = false;
    return;
  }

  // 3. 操縦データ受信時の駆動処理（確実に1受信につき1回実行）
  if (new_data_received) {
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

    // ---------------------------------------------------------
    // 前後進の駆動（Hブリッジ貫通電流防止 ＋ 初動底上げ ＋ ソフトスタート）
    // ---------------------------------------------------------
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
        // 逆転時は1周期ニュートラルを挿入して貫通電流を防止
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
        // 逆転時は1周期ニュートラルを挿入して貫通電流を防止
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

    // ---------------------------------------------------------
    // 右左折の駆動（Hブリッジ貫通電流防止：逆転時1周期ニュートラル挿入）
    // ---------------------------------------------------------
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

    // ---------------------------------------------------------
    // ターボ・汎用出力（オリジナル通りのヒステリシス2値判定）
    // ---------------------------------------------------------
    if (bat_state == 1) {
      digitalWrite(OUT_TRB, LOW);
    } else {
      if (msg.trb > 200) digitalWrite(OUT_TRB, HIGH);
      else if (msg.trb < 50) digitalWrite(OUT_TRB, LOW);
    }

    if (msg.gpout > 200) digitalWrite(OUT_GPOUT, HIGH);
    else if (msg.gpout < 50) digitalWrite(OUT_GPOUT, LOW);
  }
}
