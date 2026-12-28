// 【Status: Beta / 検証版】コンパイル確認済・実機フィールドテスト中
// ※安定稼働実績のある従来版は「RC24NOW（ESP02版）」をご利用ください。

// Original Base Project: 名張市つつじが丘おもちゃ病院 院長 Dr.大泉 (Google Drive公開版 RC24)
// Modified & Ported by ToyDr-W for ESP-WROOM-02 (ESP8266) [RC24_ESP02_BDY_REV3]
// 継承・拡張: 相手MAC固定・Hブリッジ貫通電流防止を継承し、内蔵VCC電圧監視保護・初動トルク底上げ(PWM_MIN)・ソフトスタートを追加
// REV3変更点: 統合版v1.1.1-beta.2の最新機能を取り込み。
//   ・無通信でも相手MACを書き替えず元の相手からの回復を待つ（3秒自動解除を廃止、Dr.大泉氏の助言）
//   ・コントローラー側だけリセットした場合はhello放送へ、固定済み相手とMACが一致した車体だけが返信して当初のペアへ復旧
//   ・チャンネル方式はスキャン(候補1/3/6/8/11ch、初期値)／固定CH3を冒頭定義で選択可能

#include <ESP8266WiFi.h>
#include <espnow.h>

// 外部TOUTピンを使わず、マイコン内部の電源電圧(VCC)を直接測定する設定
ADC_MODE(ADC_VCC);

//==============================================
// アプリケーション設定値
//==============================================
#define RCV_TMR       200   // 無通信安全停止時間 [ms]
#define PWM_FREQ      400   // PWM周波数 [Hz]
#define PWM_RANGE     511   // PWM分解能 (0〜511)
#define PWM_MIN       120   // モーターが動き始める最小PWM値 (0〜511の間で実機調整 / 0で無効)
#define SOFT_STEP     35    // ソフトスタートの1受信周期(50ms)あたりの最大PWM増加量

// 電源電圧(VCC)監視しきい値 [mV] (初期値: 3.3V LDO出力用)
// ※ 3.7Vリチウムイオン＋3.0V LDO仕様の車体では VCC_WARN_MV=2880, VCC_STOP_MV=2720 に変更してください
#define VCC_WARN_MV   3150  // 出力制限を開始する電圧 [mV] (3.15V)
#define VCC_STOP_MV   2950  // 強制全停止する限界電圧 [mV] (2.95V / BOR直前保護)

// チャンネル方式の選択（車体側・コントローラー側で必ず同じ設定にすること）
// 1: chスキャン方式（初期値） コントローラー側が候補から最適chを選び、
//    車体側はペアリング待ちの間、候補chを巡回してMACをブロードキャストする
// 0: 固定チャンネル方式 両者とも RC24_FIXED_CHANNEL を使用する
#define RC24_USE_CHANNEL_SCAN  1
#define RC24_FIXED_CHANNEL     3
const uint8_t SCAN_CHANNELS[] = {1, 3, 6, 8, 11};
const uint8_t NUM_CHANNELS = sizeof(SCAN_CHANNELS) / sizeof(SCAN_CHANNELS[0]);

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
static uint8_t ctrl_mac[6]; // ペアリングしたコントローラーのMACアドレス（RAM上のみ保持）

struct __attribute__((packed)) RECV_MSG {
  uint8_t drv;    // 前後進 (0〜255, 中立128)
  uint8_t str;    // ステアリング (0〜255, 中立128)
  uint8_t trb;    // ターボ
  uint8_t gpout;  // 汎用出力
};

// Wi-Fi受信コールバックとメインループで共有するため volatile 指定
volatile RECV_MSG recv_msg_buf;
volatile bool new_data_received = false;
volatile bool is_paired = false;          // true: 相手MAC固定済み, false: ブロードキャスト待機中
volatile unsigned long last_recv_ms = 0;  // 最後に有効パケットを受信した時刻 [ms]

struct __attribute__((packed)) SEND_MSG {
  char id[4];         // 識別子 "RC24"
  uint8_t bdy_mac[6]; // 車体側MACアドレス
} send_msg;

// コントローラー側からのhello（リセット後の復旧用。識別子 "RC2H"）
struct __attribute__((packed)) HELLO_MSG {
  char id[4];
  uint8_t ctr_mac[6];
};
volatile bool hello_reply_pending = false;
volatile uint8_t hello_mac[6];

static uint8_t ch_idx = 0;
static unsigned long bcast_tmr = 0;

// Hブリッジ貫通電流防止用の駆動履歴フラグ
static bool hist_fwd = false;
static bool hist_bak = false;
static bool hist_lft = false;
static bool hist_rgt = false;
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
// 全出力停止関数（駆動履歴もリセット）
//==============================================
void stopAllOutputs() {
  analogWrite(OUT_FWD, 0);
  analogWrite(OUT_BAK, 0);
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
// 受信コールバック関数 (ESP8266 ESP-NOW 対応)
// 設計思想: 最初に受信したコントローラーMACをRAM上で固定し、以後は他のコントローラーを無視する
//==============================================
void recv_cb(uint8_t *mac, uint8_t *data, uint8_t len) {
  // hello受信: 固定済みの相手とMACが一致した場合だけ返信を予約する
  if (len == sizeof(HELLO_MSG) && memcmp(data, "RC2H", 4) == 0) {
    if (is_paired && memcmp(mac, ctrl_mac, 6) == 0) {
      memcpy((void *)hello_mac, mac, 6);
      hello_reply_pending = true;
    }
    return;
  }
  if (len != sizeof(RECV_MSG)) return;

  if (!is_paired) {
    // 未ペアリング状態: 最初に操縦データを送ってきたコントローラーを相手としてRAMに固定
    memcpy(ctrl_mac, mac, 6);
    is_paired = true;
  } else {
    // ペアリング済み状態: 固定した相手以外のコントローラーからのパケットはすべて無視
    if (memcmp(mac, ctrl_mac, 6) != 0) {
      return;
    }
  }

  memcpy((void *)&recv_msg_buf, data, sizeof(RECV_MSG));
  last_recv_ms = millis();
  new_data_received = true;
}

// helloへの返信（メインループから呼ぶ）
void processHelloReply() {
  if (!hello_reply_pending) return;
  hello_reply_pending = false;
  uint8_t mac[6];
  memcpy(mac, (void *)hello_mac, 6);
  if (!esp_now_is_peer_exist(mac)) {
    if (esp_now_add_peer(mac, ESP_NOW_ROLE_COMBO, 0, NULL, 0) != 0) return;
  }
  memcpy(send_msg.id, "RC24", 4);
  memcpy(send_msg.bdy_mac, bdy_mac, 6);
  esp_now_send(mac, (uint8_t *)&send_msg, sizeof(send_msg));
  Serial.println("Hello reply sent to paired controller.");
}

//==============================================
// 初期設定
//==============================================
void setup(void) {
  Serial.begin(115200);
  Serial.println("\n--- RC24 BODY (ESP02 REV3) START ---");

  // ピン初期化（即座にLOW固定）
  pinMode(LED_STS, OUTPUT);
  digitalWrite(LED_STS, LOW); // 正論理：消灯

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

  Serial.println("Setup OK. Broadcasting MAC for Pairing...");
}
//==============================================
// メインループ
//==============================================
void loop(void) {
  unsigned long now = millis();

  // 常に電源電圧を監視
  checkSupplyVoltage(now);

  // コントローラー側リセット後のhelloへ返信する
  processHelloReply();

  // 0. ローバッテリー限界停止（最優先の安全保護）
  if (bat_state == 2) {
    stopAllOutputs();
    digitalWrite(LED_STS, ((now / 100) % 2 == 0) ? HIGH : LOW); // 高速点滅（正論理）
    return;
  }

  // 1. 未ペアリング状態：候補chを巡回しながら自身のMACをブロードキャスト送信
  if (!is_paired) {
    if (now - bcast_tmr >= 70) {
      bcast_tmr = now;
#if RC24_USE_CHANNEL_SCAN
      wifi_set_channel(SCAN_CHANNELS[ch_idx]);
#else
      wifi_set_channel(RC24_FIXED_CHANNEL);
#endif

      memcpy(send_msg.id, "RC24", 4);
      memcpy(send_msg.bdy_mac, bdy_mac, 6);
      esp_now_send(BCAST_MAC, (uint8_t *)&send_msg, sizeof(send_msg));

      digitalWrite(LED_STS, (ch_idx % 2 == 0) ? HIGH : LOW);
      ch_idx = (ch_idx + 1) % NUM_CHANNELS;
    }
    return;
  }

  // 2. ペアリング済み状態の無通信監視（割り込み競合防止のため安全に時刻を取得）
  noInterrupts();
  unsigned long elapsed_since_recv = now - last_recv_ms;
  interrupts();

  // 2-A. 無通信が続いても相手MACは書き替えず、元の相手からの回復を待つ
  //      （Dr.大泉氏の助言。複数台運用時に別の個体とペアになることを防ぐ）

  // 2-B. 200ms無通信の場合：安全全停止（相手MAC固定は維持し復帰を待つ）
  if (elapsed_since_recv >= RCV_TMR) {
    stopAllOutputs();
    digitalWrite(LED_STS, LOW); // 消灯（正論理）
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
      digitalWrite(LED_STS, ((now / 500) % 2 == 0) ? HIGH : LOW);
    } else {
      digitalWrite(LED_STS, HIGH);
    }

    // ---------------------------------------------------------
    // 前後進の駆動（Hブリッジ貫通電流防止 ＋ 初動底上げ ＋ ソフトスタート）
    // ---------------------------------------------------------
    int drv = msg.drv;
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

    if (target_pwm > 0) {
      analogWrite(OUT_BAK, 0);
      if (!hist_bak) {
        if (current_pwm < PWM_MIN) current_pwm = PWM_MIN;
        else {
          current_pwm += SOFT_STEP;
          if (current_pwm > target_pwm) current_pwm = target_pwm;
        }
        analogWrite(OUT_FWD, current_pwm);
        hist_fwd = true;
      } else {
        // 逆転時は1周期ニュートラルを挿入して貫通電流を防止
        analogWrite(OUT_FWD, 0);
        current_pwm = 0;
        hist_fwd = false;
      }
      hist_bak = false;

    } else if (target_pwm < 0) {
      analogWrite(OUT_FWD, 0);
      if (!hist_fwd) {
        if (current_pwm > -PWM_MIN) current_pwm = -PWM_MIN;
        else {
          current_pwm -= SOFT_STEP;
          if (current_pwm < target_pwm) current_pwm = target_pwm;
        }
        analogWrite(OUT_BAK, -current_pwm);
        hist_bak = true;
      } else {
        // 逆転時は1周期ニュートラルを挿入して貫通電流を防止
        analogWrite(OUT_BAK, 0);
        current_pwm = 0;
        hist_bak = false;
      }
      hist_fwd = false;

    } else {
      analogWrite(OUT_FWD, 0);
      analogWrite(OUT_BAK, 0);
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

