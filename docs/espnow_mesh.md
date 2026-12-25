# ESP-NOW Mesh

## Overview

`components/services/espnow_mesh` は、1 つの拠点の中の CYD どうしを ESP-NOW でつなぐメッシュです。Wi-Fi AP は要りません。

- 規模の想定は 1 拠点 11〜50 台 (1 台が覚える相手は 64 台まで)
- 値の収集 (各端末 → 親機) と、通知・指令 (任意の端末 → 1 台または全台) の両方を運ぶ
- 1 通は 200 バイトまで。長いデータの分割は利用側で行う
- 全端末が同じファームウェア。親機かどうかは画面で切り替え、NVS に保存する

English supplement: the mesh owns the radio and its channel for the whole uptime. It is built instead of Wi-Fi STA, never beside it: joining an AP would move the unit to the AP's channel and cut it off from the mesh. Internet access goes through an external ESP32 (see External Uplink).

## Setup

`./scripts/idf-menuconfig.sh` の `ESP-NOW Mesh` で設定します。**同じ拠点の全端末で同じ値**にしてください。

| 設定 | 既定 | 内容 |
|---|---|---|
| `CONFIG_ESPNOW_MESH_PASSPHRASE` | 空 | 必須。16 文字以上。短いとメッシュは起動せず、画面に理由が出る |
| `CONFIG_ESPNOW_MESH_SITE_ID` | 1 | 拠点の番号。番号が違えば、電波が届いても別の網になる |
| `CONFIG_ESPNOW_MESH_CHANNEL` | 1 | 拠点の AP と重ならないチャネルを選ぶ |
| `CONFIG_ESPNOW_MESH_MAX_HOPS` | 8 | 届くまでに通る無線区間の上限 |
| `CONFIG_ESPNOW_MESH_HELLO_INTERVAL_SECONDS` | 60 | 生存通知の間隔。この 3.5 倍の時間聞こえないと「応答なし」 |

passphrase は `sdkconfig` (コミット対象外) に入ります。`sdkconfig.defaults` に書かないでください。

起動するとアプリ一覧が出ます。「メッシュ」を開くと、見えている端末と電波の強さが分かります。端末の行を押すとその端末へ、「全台テスト」で全端末へテスト送信します。親機にする端末で「親機にする」を 2 回押してください。

起動直後は一覧が空に見えることがあります。ほかの端末は、次の生存通知 (最長で 1 分ほど) が届いたときに載ります。

## Public API

```c
#include "espnow_mesh.h"

static void on_message(const espnow_mesh_message_t *message, void *ctx) { /* queue へ渡す */ }
static void on_result(const espnow_mesh_result_t *result, void *ctx) { /* acked かどうか */ }

static const espnow_mesh_handler_t handler = { .on_message = on_message, .on_result = on_result };
espnow_mesh_register_handler(MY_PORT, &handler);

uint32_t id = 0;
esp_err_t err = espnow_mesh_send(ESPNOW_MESH_ADDR_GATEWAY, MY_PORT, &report, sizeof(report),
                                 ESPNOW_MESH_SEND_RELIABLE, &id);
```

`port` は用途を分ける番号です (アプリは 0〜249)。

| 宛先 | `SEND_ONCE` | `SEND_RELIABLE` |
|---|---|---|
| 1 台 / `ADDR_GATEWAY` | 1 回だけ送る | ACK が来るまで最大 5 回 (約 11 秒)。結果を `on_result` で返す |
| `ADDR_ALL` | 1 回だけ送る | 3 回送る。受信側では 1 通になる。ACK は無い |

English contract:

- Callbacks run on the mesh task and must not block. They may call `espnow_mesh_send()`.
- `on_result` can run before `espnow_mesh_send()` has returned to a lower-priority caller. Match results by id on your own task, as `cyd_mesh_app` does.
- A RELIABLE message is delivered once per boot of the receiver. A receiver that restarts between delivery and ACK sees it again, and `acked == false` means "not confirmed", not "not delivered". Commands must be safe to run twice.
- Messages are not ordered.
- A gateway cannot send to `ADDR_GATEWAY`: it is the destination.
- With several gateways, whichever hears the message first absorbs it. Do not rely on all of them receiving it.

## Protocol

経路表は持たず、受け取った端末がそれぞれ中継します (controlled flooding)。端末が消えても経路の作り直しは起きません。電波の混雑は次の方法で抑えます。

- 同じフレームは 1 回しか中継しない (送信元ごとの 64 個ぶんの受信記録)
- 中継の前に 4〜60ms のランダムな時間だけ待ち、その間に同じフレームを 3 回聞いたら中継をやめる
- 近くに、聞こえる相手が 2 台以下の端末がいるときは中継をやめない。その端末は自分だけを頼りにしているかもしれないため
- 再送と、上の「やめない」中継では、次の端末が中継したのが聞こえなければもう一度送る

English supplement: "heard the next unit relay it" means a copy with a lower TTL than ours. It is a hop-by-hop confirmation that costs no extra frames when things go well. Without it a 7-hop chain with 10% loss per link succeeded only about 1 time in 4 per attempt.

フレームの形式は `espnow_mesh_core.c` の先頭にあります。1 フレームは 250 バイト以下です。

## Security

- 鍵は passphrase と拠点番号から作る。フレームは AES-128-CCM (tag 8 バイト) で暗号化し、認証する。宛先と種別は読めるが、改ざんすると捨てられる
- 認証に失敗したフレームは中継もしない
- ESP-NOW 自体の暗号化は使わない。broadcast では使えないため

English contract and limits:

- One key per site. Every unit of the site can read every message and could send in another's name; the protection is against outsiders.
- The key comes from the passphrase by one HMAC, so a recorded frame allows offline guessing. Use a long random passphrase.
- Replays within a boot, and of an earlier boot, are refused. Exception: a unit that was silent for more than 10 minutes may return with a lower boot count, so frames recorded before that could be replayed while it is away. A command that must not be replayed needs its own check, such as a timestamp or a challenge.
- The passphrase sits in flash in plain text unless flash encryption is on.

「すべて初期化」で NVS を消した端末は、起動回数が小さく戻るので、ほかの端末から最長 10 分ほど無視されます。その後は自動で復帰します。ただし、その端末が送り続けていても時計は進みます (無視したフレームは「聞こえた」と数えないため)。

## Limits

- 帯域は狭い。数十バイトの状態や指令に使い、画像やログの転送には使わない
- 全端末が常時給電で、常に受信している前提
- メッシュのビルドには時刻源が無い。時計は同期しない。親機からの時刻配布は今後の課題
- 端末は MAC アドレスの下 3 バイトで表示する。名前は付けられない

## External Uplink

**未実装の設計です。** インターネットが必要な端末 (主に親機) に外付けの ESP32 をつなぎ、有線でデータをやり取りします。

```text
メッシュ ── 親機の CYD ── 有線 ── 外付け ESP32 ── Wi-Fi ── サーバー
```

### Wiring

| 方式 | CYD のピン | 向き |
|---|---|---|
| UART 直結 (3.3V) | 2 本 (TX、RX) | 同じ箱の中など、ごく短い配線 |
| 4 線式の全二重 (RS422 / RS485) | 2 本 (TX、RX) | 離して置くとき。両側に 3.3V の全二重トランシーバーが要る。方向の切り替えが無く、ソフトは UART 直結と同じ |
| 2 線式の RS485 (半二重) | 2〜3 本 | 配線を減らしたいとき。片方向ずつしか送れない |

離して置く場合は 4 線式を第一候補にします。広く出回っている CYD で外に出ている空きピンは GPIO22、GPIO27、入力専用の GPIO35 です。基板の版で違うので、配線の前に手元の基板で確かめてください。

### Modem Firmware

まず Espressif の **ESP-AT** を使います。外付け側のコードを書かずに、UART の AT コマンドで Wi-Fi 接続、TCP / TLS、HTTP、MQTT が使えます。

次のどれかに当てはまったら、外付け側を自前のファームウェアに替えます。

- 必要な通信 (証明書、再接続、時刻取得など) が AT コマンドでは安定しない
- 2 線式の RS485 が必要。AT は要求と無関係に通知を送ってくるので、半二重では衝突する
- 外付け側だけで溜めておく、まとめて送るなどの処理が要る

替えられるように、CYD 側は次の境界で分けます。

- `uplink`: アプリと親機が使う API。「このデータを送る」「受け取った」「つながっているか」だけを持つ
- `uplink_esp_at` / `uplink_custom`: その下の実装。UART とその先の手順を知るのはここだけ

English contract for the implementation to come: the uplink must not run on the mesh task. The mesh handler queues, the uplink task drains, and a slow or absent modem must never stop relaying.

UART のピンは ESP-AT のビルド済みファームウェアごとに決まっています。配線の前に、使う版の資料で確かめてください。

## Verification

- `bash test/host/run.sh`: プロトコル (`test_espnow_mesh_core.c`) と画面 (`test_mesh_view.c`)。最大 50 台の網を、損失、フレームの衝突、互いに聞こえない端末を含む仮想の電波で動かす
- `tools/cyd_sim` の `mesh_*`: 画面の見た目

English supplement: the simulated air is a simple model (fixed loss, 1 Mbps, no capture effect, no Wi-Fi traffic around). It proves the protocol logic, not the coverage of a real building. The driver glue and AES-CCM in `espnow_mesh.c` are compiled but only exercised on a device.

### Device Checklist

1. passphrase を入れずに書き込み、「メッシュ」に「パスフレーズが未設定です」と出る
2. 2 台に同じ passphrase で書き込み、1〜2 分以内に互いが「直接」で一覧に出る
3. 行を押すと「届きました」、相手の画面に「テスト受信」と出る
4. 1 台を親機にすると、相手の一覧に「親機」と出る。再起動しても残る
5. 1 台の電源を切ると、約 4 分で「応答なし」になる。入れ直すと戻る
6. 3 台以上で、端の 2 台が直接届かない距離に置くと「中継 1回」になり、テスト送信も届く
7. passphrase か拠点番号を変えた端末は、一覧に出ない
8. 設置場所で一晩動かし、「応答なし」の端末が無く、シリアルに `send failed` や `stack spare low` が続かない
