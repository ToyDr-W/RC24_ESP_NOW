// 【Status: Beta / 検証版】コンパイル確認済・実機フィールドテスト中
// ※安定稼働実績のある従来版は「RC24NOW（ESP02版）」をご利用ください。

// ESP-WROOM-02 (ESP8266) 車体側 改訂版スケッチ (回路変更不要・完全版)
// 機能: 1/6/11ch自動追従・初動トルク底上げ(PWM_MIN)・ソフトスタート・0.2秒安全停止・内蔵VCC電圧監視保護

#include <ESP8266WiFi.h>
#include <espnow.h>

// 外部TOUTピンを使わず、マイコン内部の電源電圧(VCC)を直接測定する設定
ADC_MODE(ADC_VCC);

//==============================================
// アプリケーション設定値
//==============================================
#define RCV_TMR       200   // 無通信監視時間[ms]
#define PWM_FREQ      400   // PWM周波数[Hz]
#define PWM_RANGE     511   // PWM分解能 (0〜511)
#define PWM_MIN       120   // モーターが動き始める最小PWM値 (0〜511の間で実機調整)
#define SOFT_STEP     35    // ソフトスタートの1周期(50ms)あたりの最大PWM増加量

// 電源電圧(VCC)監視しきい値 [mV] (初期値: 3.3V LDO出力用)
// ※ 3.7Vリチウムイオン＋3.0V LDO仕様の車体では VCC_WARN_MV=2880, VCC_STOP_MV=2720 に変更してください
#define VCC_WARN_MV   3150  // 出力制限を開始する電圧 [mV] (3.15V)
#define VCC_STOP_MV   2950  // 強制全停止する限界電圧 [mV] (2.95V / BOR直前保護)

// スキャン対象チャンネル（日本のWi-Fi主要3chで高速接続）
const uint8_t SCAN_CHANNELS[] = {1, 6, 11};
const uint8_t NUM_CHANNELS = 3;

//==============================================
// ポート割当て (既存ESP-WROOM-02回路図のまま)
//==============================================
#define LED_STS       16    // 通信状態表示 (IO16: 正論理 HIGHで点灯)
#define OUT_FWD       14    // 前進駆動 (IO14: PWM正論理)
#define OUT_BAK       12    // 後進駆動 (IO12: PWM正論理)
#define OUT_LFT       4     // 左折駆動 (IO4: 正論理)
#define OUT_RGT       5     // 右折駆動 (IO5: 正論理)
#define OUT_TRB       13    // ターボ駆動 (IO13: 正論理)
#define OUT_GPOUT     15    // 汎用駆動 (IO15: 正論理 / 起動時プルダウン済)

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
} recv_msg;

struct __attribute__((packed)) SEND_MSG {
  char id[4];         // 識別子 "RC24"
  uint8_t bdy_mac[6]; // 車体側MACアドレス
} send_msg;

static unsigned long tmr;
static int rcv_tmr = -1;          // -1: 未ペアリング, 0: タイムアウト停止, >0: 正常受信中
static uint8_t ch_idx = 0;
static int current_pwm = 0;

// 電源監視用変数
static float vcc_filtered = 3300.0; // 移動平均後のVCC電圧 [mV]
static uint8_t bat_state = 0;       // 0:正常, 1:電圧低下(出力50%), 2:限界停止(ロック)
static unsigned long bat_tmr = 0;

//==============================================
// 電源電圧(VCC)測定・状態判定関数
//==============================================
void checkSupplyVoltage(unsigned long now) {
  if (now - bat_tmr < 20) return;
  bat_tmr = now;

  uint16_t v_now = ESP.getVcc();
  // ローパスフィルタ（過去90% + 今回10% で突入電流の一瞬の落ち込みを吸収）
  vcc_filtered = (vcc_filtered * 0.90) + (v_now * 0.10);

  if (bat_state == 2) return; // 一度限界停止になったら電源OFFまで安全ロック

  if (vcc_filtered < VCC_STOP_MV) {
    bat_state = 2;
    Serial.printf("VCC CRITICAL! (%.0fmV) -> FORCE STOP\n", vcc_filtered);
  } else if (vcc_filtered < VCC_WARN_MV) {
    if (bat_state == 0) {
      Serial.printf("VCC LOW! (%.0fmV) -> POWER LIMIT 50%%\n", vcc_filtered);
    }
    bat_state = 1;
  } else if (vcc_filtered > (VCC_WARN_MV + 100)) {
    bat_state = 0; // ヒステリシス回復
  }
}

//==============================================
// 全出力停止関数
//==============================================
void stopAllOutputs() {
  analogWrite(OUT_FWD, 0);
  analogWrite(OUT_BAK, 0);
  digitalWrite(OUT_LFT, LOW);
  digitalWrite(OUT_RGT, LOW);
  digitalWrite(OUT_TRB, LOW);
  digitalWrite(OUT_GPOUT, LOW);
  current_pwm = 0;
}

//==============================================
// 受信コールバック関数
//==============================================
void recv_cb(uint8_t *mac, uint8_t *data, uint8_t len) {
  if (len != sizeof(recv_msg)) return;

  memcpy(&recv_msg, data, sizeof(recv_msg));
  rcv_tmr = RCV_TMR;
  Serial.printf("%02x %02x %02x %02x\n", recv_msg.drv, recv_msg.str, recv_msg.trb, recv_msg.gpout);
}

//==============================================
// 初期設定
//==============================================
void setup(void) {
  Serial.begin(115200);
  Serial.println("\n--- RC24 BODY (ESP02 REV + PWM_MIN + VCC) START ---");

  // ピン初期化（即座にLOW固定）
  pinMode(LED_STS, OUTPUT);
  digitalWrite(LED_STS, LOW);

  pinMode(OUT_FWD, OUTPUT);
  pinMode(OUT_BAK, OUTPUT);
  pinMode(OUT_LFT, OUTPUT);
  pinMode(OUT_RGT, OUTPUT);
  pinMode(OUT_TRB, OUTPUT);
  pinMode(OUT_GPOUT, OUTPUT);

  analogWriteFreq(PWM_FREQ);
  analogWriteRange(PWM_RANGE);
  stopAllOutputs();

  // 初期VCC電圧取得
  delay(50);
  vcc_filtered = ESP.getVcc();
  Serial.printf("Initial VCC: %.0fmV\n", vcc_filtered);

  // Wi-Fi / ESP-NOW 初期化
  WiFi.mode(WIFI_STA);
  WiFi.macAddress(bdy_mac);
  WiFi.disconnect();
  wifi_set_channel(SCAN_CHANNELS[0]);

  if (esp_now_init() != 0) {
    Serial.println("esp_now_init ERROR");
    ESP.restart();
  }

  esp_now_set_self_role(ESP_NOW_ROLE_COMBO);
  esp_now_add_peer(BCAST_MAC, ESP_NOW_ROLE_COMBO, 0, NULL, 0);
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

  // 常に電源電圧を監視
  checkSupplyVoltage(now);

  // 0. ローバッテリー限界停止（最優先の安全保護）
  if (bat_state == 2) {
    stopAllOutputs();
    digitalWrite(LED_STS, ((now / 100) % 2 == 0) ? HIGH : LOW); // 高速点滅
    return;
  }

  // 1. ペアリング待機中（1ch -> 6ch -> 11ch 高速巡回）
  if (rcv_tmr < 0) {
    uint8_t target_ch = SCAN_CHANNELS[ch_idx];
    wifi_set_channel(target_ch);

    memcpy(send_msg.id, "RC24", 4);
    memcpy(send_msg.bdy_mac, bdy_mac, 6);
    esp_now_send(BCAST_MAC, (uint8_t *)&send_msg, sizeof(send_msg));

    digitalWrite(LED_STS, (ch_idx % 2 == 0) ? HIGH : LOW);
    ch_idx = (ch_idx + 1) % NUM_CHANNELS;
    delay(40);
    return;
  }

  // 2. 無通信タイムアウト（安全全停止）
  if (rcv_tmr == 0) {
    stopAllOutputs();
    digitalWrite(LED_STS, LOW); // 消灯
    return;
  }

  // 3. 操縦データ受信時の駆動処理
  if (rcv_tmr == RCV_TMR) {
    rcv_tmr--;

    // ステータスLED表示（正常時は点灯、電圧低下時は0.5秒間隔で点滅）
    if (bat_state == 1) {
      digitalWrite(LED_STS, ((now / 500) % 2 == 0) ? HIGH : LOW);
    } else {
      digitalWrite(LED_STS, HIGH);
    }

    // --- 前後進（目標PWM値の計算 ＋ デッドゾーン底上げ） ---
    int drv = recv_msg.drv;
    int target_pwm = 0;

    if (drv > 131) {
      target_pwm = map(drv, 132, 255, PWM_MIN, PWM_RANGE);
      if (target_pwm > PWM_RANGE) target_pwm = PWM_RANGE;
    } else if (drv < 125) {
      target_pwm = -map(125 - drv, 1, 125, PWM_MIN, PWM_RANGE);
      if (target_pwm < -PWM_RANGE) target_pwm = -PWM_RANGE;
    }

    // 電圧低下モード(bat_state == 1)なら最大出力を50%に制限（ただしPWM_MINは下回らない）
    if (bat_state == 1 && target_pwm != 0) {
      target_pwm = target_pwm / 2;
      if (target_pwm > 0 && target_pwm < PWM_MIN) target_pwm = PWM_MIN;
      if (target_pwm < 0 && target_pwm > -PWM_MIN) target_pwm = -PWM_MIN;
    }

    // --- ソフトスタート処理（初動のPWM_MINまでは一気に立ち上げる） ---
    if (target_pwm == 0) {
      current_pwm = 0;
    } else if ((target_pwm > 0 && current_pwm < 0) || (target_pwm < 0 && current_pwm > 0)) {
      current_pwm = 0;
    } else if (target_pwm > 0) {
      if (current_pwm < PWM_MIN) current_pwm = PWM_MIN;
      if (current_pwm < target_pwm) {
        current_pwm += SOFT_STEP;
        if (current_pwm > target_pwm) current_pwm = target_pwm;
      } else if (current_pwm > target_pwm) {
        current_pwm -= SOFT_STEP;
        if (current_pwm < target_pwm) current_pwm = target_pwm;
      }
    } else if (target_pwm < 0) {
      if (current_pwm > -PWM_MIN) current_pwm = -PWM_MIN;
      if (current_pwm > target_pwm) {
        current_pwm -= SOFT_STEP;
        if (current_pwm < target_pwm) current_pwm = target_pwm;
      } else if (current_pwm < target_pwm) {
        current_pwm += SOFT_STEP;
        if (current_pwm > target_pwm) current_pwm = target_pwm;
      }
    }

    // PWM出力実行
    if (current_pwm > 0) {
      analogWrite(OUT_BAK, 0);
      analogWrite(OUT_FWD, current_pwm);
    } else if (current_pwm < 0) {
      analogWrite(OUT_FWD, 0);
      analogWrite(OUT_BAK, -current_pwm);
    } else {
      analogWrite(OUT_FWD, 0);
      analogWrite(OUT_BAK, 0);
    }

    // --- 右左折 ---
    if (recv_msg.str > 200) {
      digitalWrite(OUT_RGT, LOW);
      digitalWrite(OUT_LFT, HIGH);
    } else if (recv_msg.str < 50) {
      digitalWrite(OUT_LFT, LOW);
      digitalWrite(OUT_RGT, HIGH);
    } else {
      digitalWrite(OUT_LFT, LOW);
      digitalWrite(OUT_RGT, LOW);
    }

    // --- ターボ・汎用出力（電圧低下時はターボ無効化） ---
    if (bat_state == 1) {
      digitalWrite(OUT_TRB, LOW);
    } else {
      digitalWrite(OUT_TRB, (recv_msg.trb > 200) ? HIGH : LOW);
    }
    digitalWrite(OUT_GPOUT, (recv_msg.gpout > 200) ? HIGH : LOW);
  }

  // 受信監視タイマー減算
  if (rcv_tmr > 0) {
    rcv_tmr -= elapsed;
    if (rcv_tmr < 0) rcv_tmr = 0;
  }
}
