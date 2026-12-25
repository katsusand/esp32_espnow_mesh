# Mesh Time

## Overview

`components/services/mesh_time` は、拠点の全台の時計を 1 つに合わせる部品です。時刻をどう得るか (NTP、GPS、RTC など) には関わりません。時刻源は、どの端末に付いていても構いません。親機である必要もありません。

```text
NTP / GPS / RTC ── mesh_time_report() ── mesh_time ── この端末の時計
                                            └── メッシュ ── ほかの全端末の時計
```

今つながっている時刻源は、親機の [Uplink](uplink.md) が受け取る NTP だけです。GPS と RTC のドライバーはありません。

## Adding A Source

時刻が分かるたびに `mesh_time_report()` を呼びます。`settimeofday()` は呼びません。

```c
#include "mesh_time.h"

/* GPS: 秒の区切りが 100ms 以内で分かる場合 */
mesh_time_report(MESH_TIME_QUALITY_REFERENCE, unix_us, 100);

/* RTC: 1 秒単位で読める場合。秒の中央を渡す */
mesh_time_report(MESH_TIME_QUALITY_KEPT, unix_seconds * 1000000LL + 500000, 600);
```

| 品質 | 使う時刻源 |
|---|---|
| `MESH_TIME_QUALITY_REFERENCE` | 正しい時刻と今比べたもの (NTP、GPS) |
| `MESH_TIME_QUALITY_KEPT` | 動き続けているだけで、ずれているかもしれないもの (RTC) |

English contract:

- Times are UTC. `tolerance_ms` is how far off the source may be; the clock is not touched while it agrees within that.
- Report at least every 12 hours. A REFERENCE not repeated for 24 hours counts as KEPT.
- Start the source after `mesh_time_start()`; earlier reports return `ESP_ERR_INVALID_STATE`.
- Times before 2024 or after 2099 are refused, so an RTC with an empty battery is ignored.
- An RTC driver should write the system time back to its chip when `mesh_time_get_status()` shows a REFERENCE. Otherwise the chip's own drift returns with the next restart.

## Choosing One Source

時刻源が複数あるときは、全台が同じ 1 つに合わせます。

1. 品質の高いもの (`REFERENCE` が `KEPT` に勝つ)
2. 同じ品質なら MAC アドレスの小さい端末

選ばれなかった時刻源の端末は配布をやめ、自分の時計も選ばれたほうに合わせます。選ばれた端末から 5 分間何も聞こえなければ、次の端末が引き継ぎます。引き継ぐ端末が無ければ、各端末の時計はそのまま進みます。

## Distribution

- 選ばれた端末が 1 分ごとに全台へ時刻を送る。時計を直したときはすぐに送る
- 中継にかかる時間は、中継の回数から見積もって足す
- 差が 250ms 以内なら時計を動かさない。中継の遅れのばらつきで時計が揺れないようにするため
- 起動した端末は、通常 1〜2 分以内に合う

模擬の電波 (8 台の直列と 50 台の面、損失 10%) では、中継によるずれは最大で約 0.35 秒でした。これに時刻源そのもののずれが加わります。ESP-AT の NTP は 1 秒単位でしか読めないため、最大 0.6 秒ほどです。1 秒未満の精度が要る用途には使わないでください。

English supplement: port 251, 10 bytes, `SEND_ONCE`. A retry would carry a time that has passed, so a lost announcement is simply replaced by the next one.

## Limits

- 時刻源が 1 つも無ければ、どの端末の時計も合わない
- 選ばれた端末が止まっている間に再起動した端末は、次の時刻源が見つかるまで時計が合わない
- 拠点の鍵を持つ端末は、どれでも時刻を配れる
- 時計は後ろにも動く。経過時間を測るときは `esp_timer_get_time()` を使う
- エラーログは、時計が合うか起動から 180 秒 (`CONFIG_ERROR_LOG_STORE_TIME_WAIT_SECONDS`) 経つまで、行をメモリーに溜めてから書く

## Device Checklist

1. 親機の時計が NTP で合った後、子機の時計も 1〜2 分で合い、時計画面に「時刻同期: ○/○ ○○:○○ 成功」と出る
2. 子機だけを再起動しても、1〜2 分で合う
3. 中継が必要な距離の子機でも合い、親機と見比べて 1 秒以上ずれない
4. 親機の電源を切っても、子機の時計は進み続ける
5. 一晩動かし、時計が飛んだり戻ったりして見えない
