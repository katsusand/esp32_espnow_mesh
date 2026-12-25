# Uplink

## Overview

`components/services/uplink` は、親機の CYD を外付けの Wi-Fi モデムでインターネットへつなぐ部品です。CYD 自身の無線はメッシュ専用なので、Wi-Fi は別の ESP32 が受け持ちます。

```text
メッシュ ── 親機の CYD ── UART ── ESP32-C3-WROOM-02-N4 (ESP-AT) ── Wi-Fi ── サーバー
```

できること:

- モデムの検出、Wi-Fi への接続、切断や再起動からの復帰
- NTP の時刻をモデムから受け取り、1 時間ごとに [Mesh Time](mesh_time.md) へ渡す。全台の時計が合う
- 「メッシュ」画面に状態を表示する

まだ無いもの:

- サーバーとのデータのやり取り (HTTP、MQTT など)

English supplement: only the unit whose role is gateway opens the UART. All units run the same firmware, and the pins stay untouched on the others.

## Setup

`./scripts/idf-menuconfig.sh` の `Uplink (external Wi-Fi modem)` で設定します。

| 設定 | 既定 | 内容 |
|---|---|---|
| `CONFIG_UPLINK_WIFI_SSID` | 空 | モデムがつなぐ Wi-Fi (2.4GHz)。空なら何も送らない |
| `CONFIG_UPLINK_WIFI_PASSWORD` | 空 | パスワード。`sdkconfig.defaults` に書かない |
| `CONFIG_UPLINK_UART_TX_GPIO` | 22 | CYD → モデム |
| `CONFIG_UPLINK_UART_RX_GPIO` | 27 | モデム → CYD |
| `CONFIG_UPLINK_UART_BAUD` | 115200 | |
| `CONFIG_UPLINK_NTP_SERVER` | `ntp.nict.jp` | |

パスワードはモデムの flash には保存させません (`AT+SYSSTORE=0`)。CYD の flash には平文で入ります。

## Wiring

| CYD | ESP32-C3-WROOM-02 |
|---|---|
| GPIO22 (TX) | GPIO6 (AT の RX) |
| GPIO27 (RX) | GPIO7 (AT の TX) |
| GND | GND |

GPIO22 と GPIO27 は、広く出回っている CYD ではコネクターに出ています。基板の版で違うので、手元の基板で確かめてください。

離して置くときは、間に 3.3V の全二重トランシーバー (RS422 / RS485 の 4 線式) を両側に入れます。ソフトの変更は要りません。2 線式の RS485 は使えません。ESP-AT は要求と無関係に通知を送ってくるので、CYD の送信と衝突します。

### Module Circuit

ESP32-C3-WROOM-02-N4 は基板に載せる前のモジュールです。最低限、次の回路が要ります。設計の前に Espressif のデータシートとハードウェア設計ガイドで確かめてください。

| ピン | 接続 |
|---|---|
| 3V3 | 3.3V、500mA 以上出せるレギュレーター。10uF と 0.1uF を近くに置く |
| EN | 10kΩ で 3.3V へ、1uF で GND へ |
| GPIO9 | 10kΩ で 3.3V へ。GND へ落とすボタンを付ける (書き込みモード用) |
| GPIO8、GPIO2 | 10kΩ で 3.3V へ (起動モードを決めるピン) |
| GPIO18 / GPIO19 | USB の D- / D+ (書き込み用) |
| GPIO20 / GPIO21 | UART0 の RX / TX。USB を使わずに書き込むとき |

電源は CYD の 3.3V から取らず、5V から専用のレギュレーターで作ってください。Wi-Fi の送信時に電流が大きく増えます。アンテナの周りには銅箔や部品を置きません。CYD のアンテナからもできるだけ離します。

## Modem Firmware

Espressif の ESP-AT の、ESP32-C3 用 (`ESP32-C3-MINI-1`) を書き込みます。このモジュール専用の配布はありませんが、チップと flash の容量 (4MB) が同じです。**WROOM-02 での動作は未確認です。**

1. [ESP32-C3-MINI-1-AT-V4.1.1.0.zip](https://dl.espressif.com/esp-at/firmwares/esp32c3/ESP32-C3-MINI-1-AT-V4.1.1.0.zip) を取得して展開する。より新しい v5 系は Espressif への申し込みが必要
2. GPIO9 のボタンを押したまま電源を入れるかリセットし、書き込みモードにする
3. `factory` フォルダーの `factory_MINI-1` で始まるファイルを `0x0` に書き込む

```bash
esptool --chip esp32c3 --port PORT write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 factory/factory_MINI-1.bin
```

ファイル名とオプションは版で変わることがあるので、[ESP-AT の書き込み手順](https://docs.espressif.com/projects/esp-at/en/latest/esp32c3/Get_Started/Downloading_guide.html) も見てください。

## Design

- `uplink.h`: 利用側の API。モデムの種類や AT コマンドは出てこない
- `uplink_esp_at.c`: ESP-AT とのやり取り。SDK に依存せず、`test/host/test_uplink_esp_at.c` で確かめる
- `uplink.c`: UART、task

ESP-AT で足りなくなったら、`uplink_esp_at.c` を別の実装に替えます。目安は、必要な通信が AT では安定しないとき、2 線式の RS485 が要るとき、モデム側で溜めてから送りたいときです。

English contract:

- The uplink has its own task, below the mesh in priority. A mesh handler must queue data for it, never wait for it.
- One AT command is in flight at a time. No answer within 3 s (30 s for a join) means the modem is gone; the dialogue starts over from the probe.
- Joining is driven from here only: the modem's own reconnect is turned off, so the two never compete. Retries back off from 10 s to 5 min.
- CONNECTED means the modem has an IP address, not that any server is reachable.
- The join command holds the Wi-Fi password. Never log commands.

## Device Checklist

1. モデム無しで親機にすると「モデムが見つかりません」と出て、メッシュは普段どおり動く
2. モデムをつなぐと「Wi-Fi に接続中…」、続いて「Wi-Fi 接続中 -○○dBm」になる
3. 接続から 10 秒ほどで、親機の時計が合う (1 秒以内)。1〜2 分で子機の時計も合う
4. パスワードを間違えると「パスワードが違います」と出る
5. AP の電源を切って入れ直すと、最長 5 分ほどで自動でつながる
6. モデムの電源だけを入れ直しても、自動でつながる
7. モデムが通信している間も、子機とのテスト送信が届く
