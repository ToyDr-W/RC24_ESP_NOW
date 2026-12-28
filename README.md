# 🚀 RC24_ESP_NOW
**技適対応・ESPマイコン換装用ラジコンファームウェア（ESP-NOW）**  
*Giteki-Compliant RC Firmware for ESP Microcontrollers using ESP-NOW*

**対応マイコン**: `ESP-WROOM-02 (ESP8266)` / `ESP32-C3-WROOM-02` / `ESP8684-WROOM-02C`
**通信方式**: `ESP-NOW`（技適対応・2.4GHz帯）  
**ライセンス**: 改変・再配布時はオリジナル開発者への帰属表示（Attribution）が必要です

[🇯🇵 日本語 (Japanese)](#-日本語-japanese) | [🇺🇸 English](#-english)

---

## 🇯🇵 日本語 (Japanese)

### 📌 プロジェクト概要
技適マークのない海外製2.4GHzトイラジコンを、日本の電波法に適合したWi-Fiマイコン（**ESP-WROOM-02** / **ESP32-C3-WROOM-02**）へ換装し、ESP-NOWで動作させるためのファームウェアおよび回路資料集です。
<p align="center">
<img width="60%" alt="250920_RC24" src="https://github.com/user-attachments/assets/2848ddc7-0e38-44e9-8e20-8f7d54332ac8" />
</p>

### ✨ 主な機能・特徴
* **⚡ 自動ペアリング**: 電源を入れるだけでMACアドレスを認識し即時接続します。
* **🚗 滑らかな加減速**: PWM制御によりフルアクション制御のほか無段階のスピード調整も可能です。
* **🚀 ターボ＆汎用出力**: 前後左右に加え、ターボボタンやLED等の汎用出力に対応しています。
* **🛑 フェイルセーフ**: 電波途絶時、0.2秒以内に全モーターを自動停止します。
<p align="center">
<img width="39%" alt="250920_RC24_CTR (4)" src="https://github.com/user-attachments/assets/152f625d-9f30-4170-841a-1466d5137f5f" />
<img width="41%" alt="250926_ESP02_VTR" src="https://github.com/user-attachments/assets/8d26ec9c-0fd8-49ab-bacf-5a5c39c2b48c" />
<br>
<img width="39%" alt="250922_RC24_BDY (6)" src="https://github.com/user-attachments/assets/009e8f9c-b476-49ed-9875-21c0b7df5490" />
<img width="41%" alt="250927_RC24_No2 (4)" src="https://github.com/user-attachments/assets/53dbb4ea-41d3-4428-a5cd-c00c4c7d9d7d" />
<br>
<a href="https://github.com/user-attachments/files/34935448/RC24_ESP02_cost.pdf"><img width="60%" alt="RC24_ESP02_cost" src="https://github.com/user-attachments/assets/69c97c81-3907-42e0-af9e-acaad97ee604" /></a>
<br>
</p>
開発元でファームウェア書き込み済みの アセンブリを実費頒布 していましたが、「価格高騰のため頒布を当面休止します。(2026年8月)」と、ご案内がありました。
当方の手持ち在庫も残り少ないですが、いざマイコン換装の対象となる案件では躊躇することなく使っていきたいので、本リポジトリにノウハウを登録しておきます。

### 🧪 対応マイコン・ファームウェア一覧（ベータ版追加）

現在、実績のある**安定版（ESP02 / ESP32-C3従来版）**に加え、電源監視・ソフトスタート・空きch自動選択などを搭載した**ベータ版（検証版）**を公開しています。ESP32-C3とESP8684（ESP32-C2）については、基板とGPIOを共通化した**統合版 v1.1.1-beta.2** を追加しました。
- ハードウェア配線の最適化に伴い、一部GPIOのピン配置を変更しています（詳細はWikiのピン配置表を参照）。
修理対象のおもちゃや手持ち部品に合わせてお選びください。

### ✨ 改訂版（REV3 / ESP8684）で追加した臨床向け拡張機能

車体側の電源容量が小さいトイラジコンや、複数台が同時に走るおもちゃ病院の現場でも安心して使えるよう、以下の保護・最適化機能を追加しています（`REV2` および `ESP8684` 版共通）。

- **🔋 2段階の電源電圧監視・ローバッテリー保護**
  - 車体側の電源電圧（ESP32-C3 / ESP8684 は電池の直接分圧監視、ESP-02 は内蔵 `ESP.getVcc()` 監視）を常時チェックします。電圧が低下すると出力を50%に制限してLED点滅で知らせ、限界電圧に達すると自動停止して過放電やマイコンの瞬間リセットを防ぎます。


- **🔒 1対1の混信防止（RAM固定）＆相手MAC保持**
  - 車体は最初に受信したコントローラーのMACアドレスを記憶し、他のコントローラーからの混信を無視します。電波が途絶えると **0.2秒** で安全停止しますが、相手MACは書き替えず、元のコントローラーからの回復を待ちます。複数台同時運用時に別の個体とペアになることを防ぎます。コントローラーだけリセットした場合は、固定済みの相手とMACが一致した車体だけがhello放送へ返信し、当初のペアへ復旧します。
- **🕹 狭角スティック＋直列分圧抵抗への最適化**
  - トイラジコン特有の可動角度が狭い操縦桿に合わせ、4回平均フィルタ・中心不感帯（`VR_DEADZONE`）・フル出力到達幅（`VR_MAX_SPAN`）の調整により、全開まで滑らかに加速できます。
- **🛡 Hブリッジ貫通電流防止 ＆ ソフトスタート**
　　- 前後進や左右の急な切り返し時に1周期のニュートラルを自動挿入し、モータードライバの焼損や過電流リセットを防ぎます。

> ⚠️ **ベータ版（Beta）について**  
> ベータ版は、おもちゃ病院でいえば「新しい治療法を、退院前の経過観察つきで試している段階」です。安定版は実績のある従来の治療法、ベータ版は電源監視や混信防止など新しい工夫を取り入れた治療法で、コンパイル確認は済んでいますが、実機での経過観察を皆さんと一緒に続けているところです。
> だからこそ、うまくいった報告も、うまくいかなかった報告も、どちらも貴重なカルテになります。「こんな症状が出た」「こうしたら治った」という一言が、次のドクターの治療を助けます。どうぞ遠慮なく、Issuesからアイデアや経過をお寄せください。
> 
> **💬 動作報告・不具合・ご提案の送り方（初めての方へ）**  
> 画面上部の **[Issues]** タブをクリックし、緑色の **[New issue]** ボタンを押すと、専用の入力フォーム（**🛠️ 動作報告・不具合・改善アイデアの共有**）が表示されます。臨床現場でのテスト結果や疑問点など、どうぞお気軽にお寄せください。


| 対応マイコン | ステータス | フォルダ名（車体 / コントローラー） | 主な特徴・選ぶ目安 |
| --- | --- | --- | --- |
| **ESP-WROOM-02** (従来版) | **安定版 (Stable)** | `RC24NOW` (`RC24_ESP02_BDY` / `CTR`) | 実績豊富・情報が多い。まずは確実な修理をしたい場合。 |
| **ESP32-C3-WROOM-02** (従来版) | **安定版 (Stable)** | `RC24NOW32` (`RC24_ESP32_BDY` / `CTR`) | 開発元動作確認済みのESP32-C3安定版。まずは確実な修理をしたい場合。 |
| **ESP-WROOM-02** (改訂3版) | **ベータ版 (Beta)** | `RC24_ESP02_BDY_REV3` / `RC24_ESP02_CTR_REV3` | 既存のESP02資産を活かしつつ、電源監視などの機能拡張を試す場合。 |
| **ESP32-C3-WROOM-02 / ESP8684-WROOM-02C 共通** (統合版 v1.1.1-beta.2) | **ベータ版 (Beta)** | `RC24_ESP32C3_C2_BDY` / `RC24_ESP32C3_C2_CTR` | 基板パターンとGPIO番号を共通化し、同一スケッチを両モジュールへ書き込み可能。空きchスキャン（1/3/6/8/11ch）／固定CH3選択、相手MAC保持＋hello復旧、狭角スティック最適化、判別ジャンパ不要。 |

> 📦 **旧版回路図・ドキュメントについて**  
> デバイス統合前の回路図（ESP02 / ESP32-C3 / ESP8684 個別版）や旧ドキュメントは、[`Circuit_Schematic/archive`](https://github.com/ToyDr-W/RC24_ESP_NOW/tree/main/Circuit_Schematic/archive) フォルダに保管しています。旧図面で製作された基板の保守や、改訂経緯の確認にご利用ください。新規製作には現行版の図面をお使いください。


Wiki対応表の直下用

markdown
※デバイス統合前の旧版回路図は、リポジトリの [`Circuit_Schematic/archive`](https://github.com/ToyDr-W/RC24_ESP_NOW/tree/main/Circuit_Schematic/archive) フォルダに保管しています。旧図面で製作された基板の保守や、改訂経緯の確認にご利用ください。


アーカイブフォルダの場所が document/archive など別の構成になりましたら、リンク先だけ差し替えてください。整理後のフォルダ構成が決まりましたら、こちらでリンクの実在確認もします。

- **📄 調整マニュアル**：各機種の電源・走行調整マニュアル・ボード設定ガイドは [ `document` ](https://github.com/ToyDr-W/RC24_ESP_NOW/tree/main/document) フォルダ内に格納しています。
- **📐 回路図・配線図**：各機種の最新回路図・書き込み配線図は [ `Circuit_Schematic` ](https://github.com/ToyDr-W/RC24_ESP_NOW/tree/main/Circuit_Schematic) フォルダ内の画像をご参照ください。

### 📥 データのダウンロード方法
最新の回路図およびプログラム一式をダウンロードするには、 リポジトリ右上にある緑色の **`[ <> Code ]`** ボタンをクリックし、メニューの一番下にある **`Download ZIP`** から一括ダウンロードできます。
若しくは、[ここをクリックしてください。 ⬇️](https://github.com/ToyDr-W/RC24_ESP_NOW/archive/refs/heads/main.zip)
ダウンロード（51 MBのZIPファイル）が直ちに開始されます。

### 📖 詳細ドキュメント・Wiki・解説ブログ
*※外部サイトは Ctrl（MacはCmd）キーを押しながらクリックすると別タブで開けます。*

*   👉 **オリジナル開発者：名張市つつじが丘おもちゃ病院様の解説記事**
    *   [２．４ＧＨｚラジコン用ファームウェア（ＥＳＰ－ＷＲＯＯＭ－０２）の改善（汎用駆動を追加） ↗](https://tutujith.blog.fc2.com/blog-entry-1029.html)
<p align="center">
<img width="39%" alt="ESP-WROOM-02_CTRL_CCP" src="https://github.com/user-attachments/assets/a9ddf03c-3e60-4a19-b9c3-4ca1d41fa6a8" />
<img width="40%" alt="２．４ＧＨｚラジコン用ファームウェア（ＥＳＰ０２）の改善（汎用駆動を追加）換装回路図コントローラ側フルアクション" src="https://github.com/user-attachments/assets/fe277228-8867-4b7e-8af7-2bb15f8f4378" />
<br>
<img width="42%" alt="２．４ＧＨｚラジコン用ファームウェア（ＥＳＰ０２）の改善（汎用駆動を追加）換装回路図車体側" src="https://github.com/user-attachments/assets/14c3ed89-d3ba-4a07-8d90-aa1ed9a19012" />
<img width="37%" alt="２．４ＧＨｚラジコン用ファームウェア（ＥＳＰ０２）開発ボード回路図" src="https://github.com/user-attachments/assets/3ec03dbf-f80e-4f93-9d7f-6da58c180ffc" />
</p>

*   👉 **おもちゃ修理「電子カルテ」（ToyDr.わたなべ個人ブログ）**
    *   [「技適マークなし」のラジコンを、適法に治療する方法 ↗](https://blog.canpan.info/charts/archive/491)
<p align="center">
<img width="40%" alt="250920_RC24_CTR (2)" src="https://github.com/user-attachments/assets/31204058-d2ee-49a4-8827-f2ee287ff22a" />
<img width="40%" alt="250922_RC24_BDY (2)" src="https://github.com/user-attachments/assets/ab47b118-2cfa-4d05-a44c-23b41224e521" />
</p>
本プロジェクトの**回路図、詳しい使い方やカスタマイズ方法などの日本語解説**は、専用の**Wiki（ウィキ）ページ**にて（以下のリンクから最新の解説ページへ移動して）ご参照ください。

👉<a href="https://github.com/ToyDr-W/RC24_ESP_NOW/wiki/Home" target="_blank">📖 ESP02マイコン換装用ファームウェア解説・回路図（Wikiページ）へ移動する</a>

---

## ⚖️ ライセンスとオリジナル開発者への謝辞

本プログラムの根幹となる素晴らしい設計やアイデアは、**名張市つつじが丘おもちゃ病院 院長 Dr.大泉氏**が築き上げられた卓越した技術と成果物に基づいています。

この素晴らしい先行技術の存在があったからこそ、私たちは2.4GHzラジコンの適法修理という「ハイテク治療」の恩恵にあずかることができています。開発者様への深い敬意と感謝とともに、本プログラムを改変して再配布・共有される場合は、オリジナルと区別できるよう「改変した旨」を付記していただくようお願いいたします。

---

## 🔄 改訂履歴 (Change Log)
最新の回路図・改訂履歴・Arduino IDE ボード設定ガイドは **[Wiki（Home）](https://github.com/ToyDr-W/RC24_ESP_NOW/wiki)** をご覧ください。

---
---

## 🇺🇸 English

### 📌 Overview
**RC24_ESP_NOW** is an open-source firmware and hardware schematic repository for retrofitting 2.4 GHz toy RC cars with Giteki-certified Wi-Fi modules using **ESP-NOW**. It builds on the original design by Dr. Oizumi of Nabari City Tsutsujigaoka Toy Hospital, and welcomes derivative works and improvements from toy doctors everywhere, with attribution to the original developer and a note that the work has been modified.

### ✨ Key Features
* **⚡ Instant Auto-Pairing**: The body side and controller side find each other automatically on power-up, in either order. No pairing operation and no stored pairing information, so modules remain interchangeable.
* **🚗 Smooth Acceleration & Full-Action Control**: Supports both full-action directional control and stepless speed adjustment via PWM, optimized for narrow-angle toy RC sticks.
* **🚀 Turbo & Auxiliary Outputs**: Directional controls plus turbo and general-purpose outputs.
* **🛑 Fail-Safe Auto-Brake**: Halts all motors within **0.2 seconds** on signal loss.
* **🔒 Peer MAC Retention**: After pairing, each side keeps its original partner's MAC address and ignores other units, even after a long communication outage. If only the controller side is reset, it broadcasts a hello and only the body whose locked partner matches replies, restoring the original pair.
* **📶 Channel Selection**: Channel scanning over candidates 1/3/6/8/11 with adjacent-channel weighting, or a fixed CH3 mode, selectable in the sketch header.
* **🔋 Two-Stage Power Monitoring**: Output limiting and forced stop at low battery voltage to prevent over-discharge and sudden resets.

### 🧪 Firmware Lineup
| Module | Status | Folders (body / controller) |
| :--- | :--- | :--- |
| ESP-WROOM-02 (original) | Stable | `RC24NOW` |
| ESP32-C3-WROOM-02 (original) | Stable | `RC24NOW32` |
| ESP-WROOM-02 (revision 3) | Beta | `RC24_ESP02_BDY_REV3` / `RC24_ESP02_CTR_REV3` |
| ESP32-C3-WROOM-02 / ESP8684-WROOM-02C (unified v1.1.1-beta.2) | Beta | `RC24_ESP32C3_C2_BDY` / `RC24_ESP32C3_C2_CTR` |

> ⚠️ **About the Beta versions**  
> In toy-hospital terms, a beta version is "a new treatment being tried with follow-up observation before discharge." The stable versions are the proven treatments; the beta versions add new ideas such as power monitoring and interference prevention. They are compile-verified, and hardware follow-up is continuing together with the community. Reports of what worked and what did not are equally valuable case notes, so please feel free to share ideas and results via Issues.

### 📥 How to Download
Click the green **`[ <> Code ]`** button at the top right of the repository page and select **`Download ZIP`**.

### 📖 Documentation & Acknowledgements
* 📘 **[GitHub Wiki](https://github.com/ToyDr-W/RC24_ESP_NOW/wiki)** | 📝 **[Blog](https://blog.canpan.info/charts/archive/491)**
* The core design is based on the work of **Dr. Oizumi, Director of Nabari City Tsutsujigaoka Toy Hospital**. When redistributing modified versions, please credit the original developer and note that the work has been modified.

