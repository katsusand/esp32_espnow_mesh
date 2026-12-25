# ESP32 CYD ESP-NOW Mesh

拠点の中の CYD どうしを ESP-NOW でつなぐメッシュネットワークのファームウェアです。仕組み、設定、確認の手順は [docs/espnow_mesh.md](docs/espnow_mesh.md) にあります。親機を外付けの Wi-Fi モデムでインターネットへつなぐ方法は [docs/uplink.md](docs/uplink.md)、全台の時計を合わせる仕組みは [docs/mesh_time.md](docs/mesh_time.md) にあります。

最初に必要なこと:

1. `git submodule update --init` で LovyanGFX を取得する
2. `./scripts/idf-menuconfig.sh` の `ESP-NOW Mesh` で passphrase を設定する (全端末で同じ値)
3. `./scripts/idf-flash-monitor.sh PORT` で全端末に書き込む

[esp32_project](https://github.com/katsusand/esp32_project) の派生で、既定ではメッシュを有効、Wi-Fi を無効にしてビルドします。`APP_ESPNOW_MESH=0` で、元の Wi-Fi 付きの時計になります。元の更新の取り込みは `scripts/ui_fonts/merge_upstream.sh` で行います (`git remote add upstream https://github.com/katsusand/esp32_project.git` が必要)。

以下は、土台になっている時計プロジェクトの説明です。

English supplement: a derived project of esp32_project. The mesh replaces Wi-Fi STA in the default build; the two never run together. Everything below describes the base.

## Base Project: ESP32 CYD Clock

ESP32-2432S028R 系の CYD (Cheap Yellow Display) 向け ESP-IDF プロジェクトです。

TFT 表示、XPT2046 タッチ、オンボード RGB LED、ブザー、Wi-Fi セットアップ、NTP 時刻同期を組み合わせて、タッチ操作できる時計アプリとして動作します。

English supplement: This project targets ESP-IDF v5.5.6 and an ESP32 CYD-class board with 4 MB flash.

## Design Intent

このリポジトリでは、`components/apps/` がメインアプリの置き場所です。

- `components/apps/`
  プロジェクト固有の foreground app を置く層。派生プロジェクトでは、まずここを差し替える前提で考える
- `components/products/`
  productごとの機能選択、初期化順、app/serviceの接続を定義するcomposition層
- `components/platform/`
  表示、入力、LED、speaker などの board / device 寄り基盤
- `components/framework/`
  `app_shell` や `cyd_ui` など、app を載せるための実行基盤
- `components/services/`
  Wi-Fi、time sync、radio lease、scheduler など、複数 app から再利用する service
- `components/support/`
  diagnostics や wrapper などの補助層

この時計プロジェクトでは `components/apps/` に clock 系 app を載せていますが、設計上はここが入れ替え対象であり、それ以外は土台として再利用する想定です。

配置先は「画面を持つかどうか」ではなく、「主責務が何か」で判断します。

- foreground app として `app_shell` に載るものは `components/apps/`
- 複数 app から再利用する service が、必要に応じて UI も持つ場合は `components/services/`

たとえば `cyd_system_apps` は reusable でも foreground app なので `apps/` に置き、`cyd_wifi_setup` は画面を持っていても Wi-Fi service workflow の一部なので `services/` に置いています。

English supplement: Treat `components/products/` as the replaceable product composition layer and `components/apps/` as foreground application implementations. Derived projects should keep reusable `platform/`, `framework/`, `services/`, and `support/` components where possible.

## Features

- LovyanGFX ベースの 320x240 TFT 表示
- XPT2046 タッチ入力とタッチ補正値の NVS 保存
- 起動時 shortcut、未同期時、設定画面から入れる Wi-Fi scan/password setup UI
- 保存済み Wi-Fi credential によるオンデマンド接続
- NTP/SNTP による時刻同期と POSIX timezone 設定
- アプリ共通の時刻スケジューラー
- 時計画面の 24時間/12時間表示切り替え
- RGB status LED と PWM speaker
- `sdkconfig.defaults` による CYD ボード設定と 4 MB flash 設定の固定

## Hardware

主な想定ハードウェアは、ESP32-2432S028R 系の CYD です。

現在の `sdkconfig.defaults` では以下を固定しています。

- target: `esp32`
- flash size: `4MB`
- flash mode: `dio`
- flash frequency: `40m`
- display panel: `ST7789`
- display: 320x240 landscape
- touch: XPT2046 via software SPI (SCLK 25 / MOSI 32 / MISO 39 / CS 33 / IRQ 36)
- speaker GPIO: 26
- RGB LED GPIO: red 4, green 16, blue 17

パネル違いの CYD clone では、`idf.py menuconfig` の `CYD Display` から `ILI9341` / `ILI9341 variant 2` / `ST7789`、色順、反転、offset を調整してください。

English supplement: CYD clone boards often look identical but use different LCD controller initialization or color order.

## Project Structure

- Basic rule:
  `components/apps/` is the main application layer. The other component groups are the reusable base.
- `main/`: 起動するproduct compositionの選択
- `components/products/cyd_clock_composition/`: 時計製品の機能選択と起動接続
- `components/framework/system_boot/`: NVS、CYD platform、入力補正などの共通起動処理
- `components/platform/cyd_display/`: TFT 表示、画面モデル、ログビュー、タッチ低レベルアクセス
- `components/platform/cyd_input/`: タッチ/BOOT ボタン入力イベント、タッチ補正保存
- `components/framework/app_shell/`: foreground UI アプリの実行基盤
- `components/services/cyd_wifi_setup/`: Wi-Fi scan/password setup app と helper
- `components/services/esp32_wifi_sta/`: ESP-IDF Wi-Fi STA wrapper と credential 保存
- `components/services/wifi_connection/`: Wi-Fi 接続状態と接続要求の orchestration
- `components/services/time_sync/`: SNTP/NTP 時刻同期
- `components/services/app_scheduler/`: アプリ共通の時刻スケジューラー
- `components/services/sd_card_writer/`: SD カードへの継続的な書き込みを1つの task にまとめる service（ログ用）
- `components/support/boot_id/`: 起動ごとの UUID（ログの `boot:` 行に入れ、同じ起動のファイルを結びつける）
- `components/services/sd_card_status/`: SD カードの状態（未挿入・未フォーマット・空き容量なし・異常）の判定と、抜き差しからの復帰、問題を示すアイコン
- `components/apps/cyd_clock_app/`: clock app
- `components/apps/cyd_clock_alarm/`: clock app の alarm (時計の一部。`cyd_clock_app_register()` がインストールする)
- `components/apps/cyd_clock_settings_app/`: clock-specific settings app
- `components/apps/cyd_system_apps/`: reusable system info / settings / touch calibration apps
- `components/platform/cyd_status_led/`: RGB status LED
- `components/platform/cyd_speaker/`: PWM speaker
- `components/support/lovyangfx_wrapper/`: LovyanGFX を ESP-IDF component として組み込む wrapper
- `docs/`: コンポーネントごとの詳細ドキュメント
- `docs/components_reorg_plan.md`: `components/` の現状アーキテクチャと層ごとの役割
- `docs/system_apps_split_plan.md`: 共通 `INFO/SETTINGS` と clock-specific settings 分離の完了状態
- `docs/cyd_clock_settings_app.md`: clock-specific settings / scheduler diagnostics
- `docs/cyd_clock_alarm.md`: clock alarm の ownership と保存先 (app scope)
- `docs/nvs_storage.md`: NVS 保存先一覧と ownership / migration 方針
- `third_party/lovyangfx_upstream/`: LovyanGFX upstream source

## Setup

EIM 管理の ESP-IDF v5.5.6 環境を読み込んでから操作します。

```bash
source ~/.espressif/tools/activate_idf_v5.5.6.sh
```

IDF の版は派生プロジェクトと揃えています。v5.5.5 より前には戻さないでください。派生の TLS 1.2 のセッションの再開は、v5.5.5 で入った `CONFIG_MBEDTLS_DYNAMIC_BUFFER` の修正に頼っています。

English supplement: The parent and derived projects share one ESP-IDF release. Do not go below v5.5.5, whose mbedtls dynamic-buffer fix the derived TLS session resumption depends on.

`python_env` が存在する環境では `source ~/.espressif/v5.5.6/esp-idf/export.sh` でも動作することがありますが、このリポジトリでは EIM 前提のため `activate_idf_v5.5.6.sh` を優先します。

VS Code の ESP-IDF 拡張を使っている場合は、通常これらを手で意識しなくても拡張側が環境を扱います。

English supplement: For CLI usage in this repository, prefer the EIM-generated activation script. VS Code ESP-IDF extension users usually do not need to source it manually.

初回または設定変更時は menuconfig を開きます。

```bash
python "$IDF_PATH/tools/idf.py" menuconfig
```

Wi-Fi をビルド時に固定したい場合は、`ESP32 Wi-Fi STA` の `Wi-Fi SSID` と `Wi-Fi password` を設定します。

公開リポジトリでは credential を `sdkconfig.defaults` に入れないでください。このプロジェクトは SSID/password が空でも起動し、タッチ UI から Wi-Fi を選択して、接続成功後に NVS へ保存できます。

English supplement: Credentials are runtime/local configuration. Do not commit real SSID/password values.

## Build and Flash

```bash
source ~/.espressif/tools/activate_idf_v5.5.6.sh
python "$IDF_PATH/tools/idf.py" build
python "$IDF_PATH/tools/idf.py" -p PORT flash monitor
```

monitor を終了するには `Ctrl-]` を押します。

`idf.py` が見つからない場合は、ESP-IDF 環境が読み込まれていない可能性があります。先に `source ~/.espressif/tools/activate_idf_v5.5.6.sh` を実行してください。

人間や AI / IDE Assistant が `source` を読み落としやすい場合は、`scripts/` のラッパーを優先してください。

```bash
./scripts/idf-build.sh
./scripts/idf-menuconfig.sh
./scripts/idf-flash-monitor.sh /dev/cu.usbserial-XXXX
```

English supplement: These wrapper scripts are the preferred execution entry points for repeatable local work because they load the pinned ESP-IDF environment and default `DEV=1` automatically.

## Troubleshooting

まずは `./scripts/idf-build.sh`、`./scripts/idf-menuconfig.sh`、`./scripts/idf-flash-monitor.sh` のラッパーを優先してください。`source` の読み忘れや `DEV=1` の付け忘れを避けやすくなります。

### activate_idf_v5.5.6.sh が非ゼロ終了する

注意:

- EIM が生成する `activate_idf_v5.5.6.sh` は、環境変数の設定自体は成功していても、シェルや呼び出し方によっては非ゼロ終了になることがある
- そのため、AI / IDE Assistant や自動化が `set -e` 前提で `source ~/.espressif/tools/activate_idf_v5.5.6.sh && ...` のように書くと、実際には `idf.py` 実行前に止まることがある
- そのような環境では、`source ~/.espressif/tools/activate_idf_v5.5.6.sh || true` のように activation script の返り値だけ吸収してから `python "$IDF_PATH/tools/idf.py" ...` を実行すると切り分けしやすい

English supplement: On some macOS/EIM setups, `activate_idf_v5.5.6.sh` may populate the environment correctly but still return a non-zero status. Automation that assumes `set -e` semantics should account for this.

### psutil の PermissionError が出る

以下のようなエラーが出る場合があります。

```text
PermissionError: [Errno 1] Operation not permitted
```

- これは `idf_component_manager` が `psutil` 経由でプロセス列挙を行う際に、macOS の sandbox / 権限制限へ当たっている可能性がある
- 少なくともこのプロジェクトでは、ソースコード不備よりも先に「実行環境の制限」を疑う方が切り分けしやすい
- Codex など sandbox 付き環境では、ビルドコマンドを権限付きで再実行すると通ることがある

English supplement: If `idf_component_manager` fails inside `psutil` with `PermissionError`, prioritize checking sandbox or process-enumeration restrictions before investigating source changes.

## New Mac Setup

新しい Mac でこのプロジェクトを扱うときは、まず「Codex の状態を移す」のではなく、「このリポジトリを同じ前提で扱える環境を作る」と考えてください。

このセクションは、ユーザー自身の覚書としても、AI / IDE Assistant がセットアップや運用を案内する際の基準としても使うことを意図しています。

ESP-IDF の導入は、[Espressif 公式ドキュメントの macOS 向け EIM CLI 手順](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/macos-setup.html)を基準にします。

English supplement: Use Espressif Installation Manager (EIM) CLI as the preferred macOS setup path for this project.

Homebrew がまだ入っていない場合は、先に Homebrew をインストールして、このシェルで `brew` を使えるようにします。

```bash
command -v brew
```

`brew` が見つからない場合：

```bash
/bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"

echo >> ~/.zprofile
echo 'eval "$(/opt/homebrew/bin/brew shellenv zsh)"' >> ~/.zprofile
eval "$(/opt/homebrew/bin/brew shellenv zsh)"
```

English supplement: The `/opt/homebrew` path is the default Homebrew location on Apple Silicon Macs.

次に EIM CLI の前提パッケージを入れます。

```bash
brew install libgcrypt glib pixman sdl2 libslirp dfu-util cmake python
```

EIM repository を Homebrew に追加します。

```bash
brew tap espressif/eim
```

今の Homebrew は、公式以外の tap を信頼しないと読み込みません。`Refusing to load ... from untrusted tap espressif/eim` と出る場合は、tap を信頼してから続けます。

```bash
brew trust espressif/eim
```

EIM CLI を入れます。

```bash
brew install eim
```

インストール後、`brew` や `eim` がすぐ使えない場合は、新しい terminal session を開くか、現在の zsh を再起動します。

```bash
exec zsh
```

次に、このプロジェクトで固定している ESP-IDF v5.5.6 を EIM CLI で導入します。

```bash
eim install -i v5.5.6
```

`eim install` は、ESP-IDF 用の Python の venv を作るときに、使える版の Python を自分で探します。2026-10 時点で、EIM 0.20.1 は Homebrew の `python3` が 3.15 のとき、入っていた 3.14 を選んで通りました。古い EIM（0.11.2）は PATH の先頭の `python3`（3.15）を使おうとして、`[FAIL] Python Version` で止まっていました。この表示が出たら、まず EIM を上げてください。

```bash
brew upgrade eim
```

English supplement: EIM 0.20.1 picks a supported interpreter by itself (it chose python@3.14 when Homebrew's python3 was 3.15). On older EIM, a `[FAIL] Python Version` from its sanity check is fixed by upgrading EIM; a supported Python (for example `python@3.14`) must still be installed.

インストール後、`~/.espressif/tools/activate_idf_v5.5.6.sh` が存在することを確認します。

```bash
test -f ~/.espressif/tools/activate_idf_v5.5.6.sh
```

基本手順は以下です。

1. Git でこのリポジトリを clone する
2. Homebrew がなければインストールする
3. EIM CLI で ESP-IDF v5.5.6 を導入する
4. LovyanGFX submodule を取得する
5. `~/.espressif/tools/activate_idf_v5.5.6.sh` が存在することを確認する
6. このリポジトリ直下で `source ~/.espressif/tools/activate_idf_v5.5.6.sh` を実行する
7. 必要に応じて `idf.py menuconfig` を開く
8. `DEV=1 python "$IDF_PATH/tools/idf.py" build` で開発用ビルドを行う

English supplement: Treat this repository as the source of truth for project intent and workflow. A new Mac should recreate the same ESP-IDF environment rather than trying to reuse another machine's generated build outputs.

LovyanGFX は `third_party/lovyangfx_upstream` に submodule として配置します。新しく clone する場合は submodule も一緒に取得します。

```bash
git clone --recurse-submodules REPOSITORY_URL
```

すでに clone 済みの場合は、このリポジトリ直下で submodule を初期化・取得します。

```bash
git submodule update --init --recursive
```

English supplement: `components/support/lovyangfx_wrapper` builds LovyanGFX from `third_party/lovyangfx_upstream/src`, so an empty submodule directory is not a valid build state.

AI / IDE Assistant 向け運用ルール：

- このプロジェクトでは、通常のローカル開発は `DEV=1` を前提として案内する
- 新しい Mac への ESP-IDF 導入は、まず EIM CLI による `eim install -i v5.5.6` を案内する
- clone 後は `third_party/lovyangfx_upstream` の LovyanGFX submodule が取得済みか確認する
- 可能なら `./scripts/idf-build.sh`、`./scripts/idf-menuconfig.sh`、`./scripts/idf-flash-monitor.sh` を優先して使う
- `idf.py` を直接使う場合は、EIM 前提として `source ~/.espressif/tools/activate_idf_v5.5.6.sh` の実行を前提にする
- `activate_idf_v5.5.6.sh` が環境設定後に非ゼロ終了する環境では、`set -e` 前提の自動化でそのまま連結しない
- macOS 上の sandbox / 権限制限で `psutil` が `PermissionError: [Errno 1] Operation not permitted` を返す場合、これはソース不備ではなくプロセス列挙制限の可能性を優先して確認する
- `build/` は環境依存の生成物として扱い、別の Mac で作られた `build/` の再利用を前提にしない
- `sdkconfig` はローカル生成物として扱い、共有すべき基準値は `sdkconfig.defaults` を参照する

ユーザー向けメモ：

- 普段の自分用運用では、`DEV=1` を付けたビルドを標準とする
- 実機書き込み前提の開発では、release 相当よりもまず `DEV=1` の開発用ビルドを使う
- 別 Mac で作った `build/` を残したまま別環境で触ると、`fullclean` や `menuconfig` まわりで扱いづらくなることがある

## Development Flow

このプロジェクトでは、通常の組み込み開発フローとして `DEV=1` を付けた開発用ビルドを標準とします。

```bash
source ~/.espressif/tools/activate_idf_v5.5.6.sh
DEV=1 python "$IDF_PATH/tools/idf.py" build
DEV=1 python "$IDF_PATH/tools/idf.py" -p PORT flash monitor
```

または、ラッパースクリプトを使っても同じです。

```bash
./scripts/idf-build.sh
./scripts/idf-flash-monitor.sh /dev/cu.usbserial-XXXX
```

`DEV=1` が設定されている場合、ビルド時に `APP_DEV=1` が定義されます。

`DEV` は CMake の構成（configure）時に読まれ、その結果が `build/` に残ります。そのため `DEV=1 ninja -C build` の `DEV=1` は、CMake の再実行が起きない限り効きません。`idf.py build` も既存の `build/` では通常 CMake を再実行しないので、`scripts/idf-build.sh` でも同じです。`APP_DEV` の有無を切り替えたいときは、切り替えたい `DEV` を付けて `idf.py reconfigure` を実行します。

English supplement: `DEV` is read at CMake configure time and baked into `build/`. Passing `DEV=1` to a plain `ninja` run has no effect unless CMake re-runs; reconfigure to change `APP_DEV`.

VS Code の ESP-IDF 拡張からビルドする場合も、`DEV=1` が漏れないように `.vscode/settings.json` に以下を入れておきます。

```json
"idf.customExtraVars": {
    "DEV": "1"
}
```

`.vscode/` は `.gitignore` の対象でリポジトリには含まれないため、各環境のローカル設定として入れてください。

English supplement: Unless there is a specific reason to validate a non-development build, assume `DEV=1` for normal firmware iteration and device flashing.

AI / IDE Assistant は、ユーザーから明示的に別条件を指定されていない限り、ビルド手順の案内では `DEV=1` を優先してください。

## Host Tests

SDK に依存しない判断（SD カードの状態、アイコンの絵など）は、ホストの C コンパイラで検証できます。実機は要りません。

```bash
bash test/host/run.sh
```

`test/host/stub/` の最小限の ESP-IDF スタブに対して、component の実際のソースをコンパイルします。SDSPI ドライバ、実物のカード、画面は対象外なので、それらは実機で確認してください。詳細は [SD Card Status](docs/sd_card_status.md#tests) を参照してください。

English supplement: the host tests compile the real component sources against minimal stubs, so they cover decisions and state machines, not drivers or hardware.

## Build Directory Handling

`build/` はマシン依存・環境依存の生成物です。別の Mac、別の Python 環境、別の ESP-IDF セットアップで作られた `build/` を、そのまま安全に再利用できる前提では扱いません。

このプロジェクトでは、`fullclean` や `menuconfig` を安定して使える状態を保つため、以下を運用ルールとします。

- `build/` を共有資産として扱わない
- 別環境で生成された `build/` を設計根拠や再利用前提にしない
- `idf.py fullclean` が削除を拒否した場合、AI / IDE Assistant は自動削除しない
- 必要ならユーザーが `build/` を手動削除してから再生成する
- ESP-IDF の版を上げたときも、前の版で作った `build/` は使い回さず作り直す。ローカルの `sdkconfig` は新しい版の `idf.py` が設定名の変更を自動で書き換えるので、残してよい

English supplement: Avoid preserving a build directory across different machines when you still need reliable `idf.py menuconfig` and `idf.py fullclean` behavior.

特に、別 Mac で一度ビルドしたあとに元の Mac へ戻る運用では、`build/` を持ち回るより、その環境ごとに再生成する方が安全です。

## Wi-Fi Setup

起動時に設定済み credential がある場合でも、`wifi_connection` は通常 Wi-Fi radio を開始せず、`OFF` 状態で待機します。NTP 同期など Wi-Fi を使う処理が `wifi_connection_acquire()` した期間だけ接続し、処理完了後の `wifi_connection_release()` で利用者がいなくなると Wi-Fi を OFF に戻します。

現在の UI 構造は `main -> app_shell -> clock app / settings app / wifi setup app` です。SSID が未設定、未同期状態での接続失敗、または起動時にタッチ IRQ が LOW の場合は Wi-Fi setup app に入れます。同期済みの通常時計画面から Wi-Fi 設定へ入る場合は、「設定」の「ネットワーク1」ページから「Wi-Fi を設定する」を選択します。

一度でも NTP 同期に成功した後は、再同期の接続失敗だけでは自動的に setup UI へ入らず、時計画面を維持します。

setup flow は以下です。

1. 周辺 AP をスキャンする
2. SSID 一覧を表示する
3. タッチキーボードで password を入力する
4. 「保存」で接続テストを行う
5. 成功した場合だけ SSID/password を NVS に保存する

保存先は `esp32_wifi_sta` コンポーネントの NVS namespace です。`CONFIG_ESP32_WIFI_STA_SSID` が空の場合、次回起動時に保存済み credential が default configuration として使われます。

## Wi-Fi Build Switch

Wi-Fi STA 機能をバイナリから外したい派生ビルドでは、CMake 再構成時に `APP_WIFI_STA=0` を指定します。

```bash
source ~/.espressif/tools/activate_idf_v5.5.6.sh || true
APP_WIFI_STA=0 python "$IDF_PATH/tools/idf.py" reconfigure
APP_WIFI_STA=0 DEV=1 ninja -C build
```

通常の Wi-Fi 有効ビルドへ戻す場合は、`APP_WIFI_STA` を未指定にして再構成します。

```bash
source ~/.espressif/tools/activate_idf_v5.5.6.sh || true
python "$IDF_PATH/tools/idf.py" reconfigure
DEV=1 ninja -C build
```

`APP_WIFI_STA=0` では `esp32_wifi_sta`、`wifi_profile_store`、`wifi_connection`、`radio_manager`、`time_sync`、`cyd_wifi_setup` が stub 実装へ切り替わります。アプリ側の API 呼び出しは残せますが、Wi-Fi 接続・NTP 同期・Wi-Fi setup は実行されません。

English supplement: `APP_WIFI_STA` is a build-time feature switch. Kconfig options such as `CONFIG_ESP32_WIFI_STA_ENABLED` still describe runtime defaults and menuconfig intent, but they are not used for component source/dependency selection.

詳しい判断基準は [Build Feature Switches](docs/build_feature_switches.md) にまとめています。特に、component の `CMakeLists.txt` で source/dependency を切り替える場合は `CONFIG_*` を使わず、CMake 再構成時に見える build-time switch を使います。

## Time Sync and Clock

`CONFIG_ESP32_WIFI_STA_AUTO_START` が有効な場合、`cyd_clock_composition_start()` は共通boot完了後に `wifi_connection_start()`、`radio_manager_start()`、`time_sync_start()` を順に呼びます。`wifi_connection_start()` は管理taskを常駐させますが、通常起動では Wi-Fi radio を開始しません。`time_sync` は `radio_manager` から `RADIO_MANAGER_CAP_INTERNET` の lease を取得している間だけ Wi-Fi を利用します。

一度も NTP 同期に成功していない状態では、Wi-Fi 接続失敗時に setup UI へ遷移できます。一度でも同期に成功した後は、再同期の Wi-Fi 接続失敗では setup UI に遷移せず、時計表示を維持します。

時刻同期前は時計画面に「時刻を合わせています…」が表示されます。年が 2024 年以上になったら同期済みとして扱い、現在時刻と日付を表示します。

時刻表示部分をタップすると 24時間表示と 12時間表示が切り替わります。長押しはタップ扱いをキャンセルするだけで、Wi-Fi setup app への shortcut ではありません。設定の「ネットワーク2」ページの「今すぐ時刻を合わせる」を押すと、その場で time sync を前倒し要求できます。Wi-Fi が落ちている場合は再接続も試みます。

timezone は `Time Sync` の `CONFIG_TIME_SYNC_TIMEZONE` で既定値を設定し、設定の「時刻」ページの「タイムゾーン」で変更できます。標準は `JST-9` です。

## Configuration Defaults

このリポジトリでは `sdkconfig` は `.gitignore` 対象で、`sdkconfig.defaults` を公開用の既定値として管理します。

`build/` を削除しても、通常 `sdkconfig` は消えません。ただし `sdkconfig` を削除して再生成する場合、`sdkconfig.defaults` に入っていない値は Kconfig の default に戻ります。

4 MB flash を維持するため、`sdkconfig.defaults` には以下を入れています。

```ini
CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y
CONFIG_ESPTOOLPY_FLASHSIZE="4MB"
```

English supplement: `sdkconfig.defaults` is the project baseline. Local `sdkconfig` is generated and may contain machine/user-specific values.

## Partition Layout

`partitions.csv` は 4 MB flash の単一 `factory` アプリ構成です。OTA 更新は使っていないため、OTA の 2 面構成はやめ、アプリ区画を 3MB にしています。日本語 UI のアンチエイリアスフォントを入れるための容量です（[docs/ui_japanese_platform_plan.md](docs/ui_japanese_platform_plan.md)）。

```text
nvs,      data, nvs,     0xa000,    140K
phy_init, data, phy,     0x2f000,     4K
factory,  app,  factory, 0x30000,  3072K
storage,  data, fat,     0x330000,  832K
```

0x2d000-0x2f000 は旧 `otadata` の位置で、未使用です。ほかの区画を動かさないために空けています。

`storage` の subtype を `fat` にしているのは、SD カード用に FATFS が既にリンクされているためです。追加のファイルシステムを持ち込まずに済み、アプリからは `/sdcard` と同じ扱いにできます。

English supplement: app partitions must be 0x10000-aligned. When the OTA slots were merged into `factory`, every data partition kept its offset and size, so moving from the old dual-OTA layout only needs a normal `flash` (no erase): `nvs` and `storage` survive.

旧 dual OTA 構成からの移行は、通常の書き込みで済みます（全消去は不要で、NVS と内部ストレージは残ります）。

```bash
source ~/.espressif/tools/activate_idf_v5.5.6.sh; python "$IDF_PATH/tools/idf.py" flash monitor
```

## Documentation

詳細は `docs/` を参照してください。

- [CYD Display Driver](docs/cyd_display.md)
- [App Shell](docs/app_shell.md)
- [App Registry](docs/app_registry.md)
- [App Launcher](docs/app_launcher.md)
- [CYD UI Helper](docs/cyd_ui.md)
- [CYD UI Fonts](docs/cyd_ui_fonts.md)
- [CYD Simulator](docs/cyd_sim.md)
- [UI Japanese Platform Plan](docs/ui_japanese_platform_plan.md)
- [CYD Input Driver](docs/cyd_input.md)
- [System Boot](docs/system_boot.md)
- [Build Feature Switches](docs/build_feature_switches.md)
- [CYD Wi-Fi Setup](docs/cyd_wifi_setup.md)
- [CYD System Apps](docs/cyd_system_apps.md)
- [Settings PIN](docs/settings_pin.md)
- [ESP32 Wi-Fi STA](docs/esp32_wifi_sta.md)
- [Wi-Fi Connection](docs/wifi_connection.md)
- [Wi-Fi RSSI History](docs/wifi_rssi_history.md)
- [Sampling Service Pattern](docs/sampling_service.md)
- [Time Tick](docs/time_tick.md)
- [Time Sync](docs/time_sync.md)
- [SD Card Storage](docs/sd_card_storage.md)
- [SD Card Writer](docs/sd_card_writer.md)
- [SD Card Status](docs/sd_card_status.md)
- [SD Card Files](docs/sd_card_files.md)
- [Error Log Store](docs/error_log_store.md)
- [Boot ID](docs/boot_id.md)
- [CYD Clock App](docs/cyd_clock_app.md)
- [CYD Clock Alarm](docs/cyd_clock_alarm.md)
- [CYD Clock Composition](docs/cyd_clock_composition.md)
- [CYD Status LED Driver](docs/cyd_status_led.md)
- [CYD Speaker Driver](docs/cyd_speaker.md)
- [LovyanGFX Wrapper](docs/lovyangfx_wrapper.md)
- [License](docs/license.md)

## Troubleshooting

### Display colors or orientation are wrong

`idf.py menuconfig` の `CYD Display` で panel type、rotation、RGB order、invert、offset を調整してください。

### Flash size becomes 2 MB

`sdkconfig.defaults` に 4 MB 設定が入っているか確認し、必要なら `sdkconfig` を再生成してください。

```bash
source ~/.espressif/v5.5.6/esp-idf/export.sh
idf.py reconfigure
```

それでもローカルの `sdkconfig` が 2 MB のままなら、credential など必要なローカル設定を退避した上で `sdkconfig` を作り直してください。

### Fullclean cannot remove build

別環境で生成された `build/` のため `idf.py fullclean` が削除を拒否する場合があります。その場合、このプロジェクトでは自動削除せず、内容を確認した上で手動で `build/` を削除してください。

### AI build stops at psutil PermissionError

特に macOS 上で AI / IDE Assistant が sandbox 付きで `idf.py build` や `idf.py fullclean` を実行すると、`idf_component_manager` 内の `psutil` がプロセス列挙で失敗し、`PermissionError: [Errno 1] Operation not permitted` で止まることがあります。

この場合は、まずソースエラーではなく実行権限の制限を疑ってください。

- `activate_idf_v5.5.6.sh` で環境を読み込んでも止まる場合がある
- まず activation script の返り値で止まっていないか確認する
- その上で `psutil` の `PermissionError` が出ているなら、権限付きで同じビルドを再実行して純粋なビルド成否を確認する

English supplement: On macOS, sandboxed AI-driven builds may fail before real compilation because `psutil` in `idf_component_manager` cannot enumerate processes. Treat this as an execution-environment issue first, not a firmware source regression.

### LovyanGFX is missing

`LovyanGFX.hpp` が見つからない、または `third_party/lovyangfx_upstream/src` が存在しない場合は、LovyanGFX submodule が未取得です。

```bash
git submodule update --init --recursive
```

`third_party/lovyangfx_upstream` が空のままでは `components/support/lovyangfx_wrapper` をビルドできません。

### Wi-Fi setup does not start

タッチ IRQ GPIO、タッチ補正、`CONFIG_CYD_TOUCH_ENABLED`、`CONFIG_CYD_TOUCH_PIN_INT` を確認してください。タッチ IRQ を使った起動時 shortcut が使えない場合でも、SSID 未設定や未同期状態での接続失敗時には setup UI へ入れます。同期済みの時計画面からは `SETTINGS` の `Wi-Fi Setup` で setup UI に入ります。

## License

このプロジェクトで `main/`、`components/`、`docs/`、ルートの設定ファイルとして管理している自作コードとドキュメントは、Apache License 2.0 の下で公開します。ライセンス本文は [LICENSE](LICENSE) を参照してください。

`third_party/lovyangfx_upstream/` に含まれる LovyanGFX upstream source、フォント、ユーティリティは、このプロジェクト本体の Apache License 2.0 ではなく、同ディレクトリ内の upstream ライセンスに従います。詳細は [License](docs/license.md) を参照してください。
