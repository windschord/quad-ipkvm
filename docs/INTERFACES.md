# 境界の契約 (INTERFACES)

作成: 2026-10-31。`docs/ANTIGRAVITY_HANDOFF.md` の分担（HDMI 周り = Antigravity、それ以外 = Claude）の**境界**を固定する。
この契約を変えるときは、PR の本文に「契約の変更」の節を設け、**両方の担当が合意してから**マージする（合意の記録は PR のコメント）。

---

## 1. 映像: HDMI 担当 → 配信側（Claude 担当）

**HDMI 担当（Antigravity）が作るもの**は、JPEG のフレームを `frame_hub` に publish する `video_source_t` の実装（`csi_video_source`）まで。**配信（`WS /video`）、認証、ビューアは Claude 担当**で、この契約の外側にある。

### 1.1 `video_source_t`（`components/frame_hub/include/video_source.h`。すでにある）

```c
typedef struct video_source_t video_source_t;
struct video_source_t {
    const char *name;
    int  (*start)(const video_source_t *source, frame_hub_t *hub);  // 0 = 成功
    void (*stop)(const video_source_t *source);
    void *ctx;
};
```

- `start` は、publish するタスクを起動して**すぐに戻る**（ブロックしない）。`stop` は、タスクを止め、確保した資源を解放する。
- 実装の例: `components/test_pattern_source`（`test_pattern_source_get()`）。HDMI 担当は、同じ形で `csi_video_source_get()` を提供する。
- `app_main`（`main/main.c`）は、Kconfig の選択に応じて、使う `video_source_t` を 1 つ選んで `start` を呼ぶ（P2b-6 で `CONFIG_VIDEO_SOURCE_*` の選択を足す）。

### 1.2 `frame_hub` の publish の規則（`components/frame_hub/include/frame_hub.h`）

- publish は **1 つのスレッド**から行う（`frame_hub_begin_publish` → データを書く → `frame_hub_commit`）。書けなかったときは `frame_hub_abort_publish`。
- `frame_hub_commit(hub, frame, size, width, height, timestamp_ms)`: `size` は JPEG のバイト数、`width` / `height` は画素数、`timestamp_ms` は単調増加のミリ秒。
- `frame_hub_begin_publish(hub, required_size)` が `NULL` を返したら、**そのフレームを捨てる**。待たない。`NULL` の理由は 2 つある。(a) プールが埋まっている（クライアントが遅い）: `frame_hub` の統計 `dropped_frames` に**数えられる**。(b) `required_size` が 0、または `max_frame_size` を超える: **`dropped_frames` には数えられない**（実装は黙って `NULL` を返す）。(b) は HDMI 担当側で数えて記録する（ログか自前の統計）。
- フレームのバッファは `frame_hub` が管理する（`alloc_cb`）。`max_frame_size` を超える JPEG は publish しない（上の (b)。`frame_hub_commit` に超過した `size` を渡した場合は、`frame_hub` が捨てて `dropped_frames` に数えるが、先に `begin_publish` が `NULL` を返すので通常は届かない）。`max_frame_size` / `pool_size` の既定は `main/Kconfig.projbuild` の `FRAME_HUB_*`。**1080p の JPEG が収まらないときは、HDMI 担当が `FRAME_HUB_*` の値の変更を PR で提案する**（共有ファイルの規則は `ANTIGRAVITY_HANDOFF.md` の 5 章）。
- JPEG は、**ブラウザの `createImageBitmap` が解釈できる、通常のベースライン JPEG**（SOI `FFD8` で始まり EOI `FFD9` で終わる）。

### 1.3 映像の状態（P5 で使う。いまは任意）

KVM の切替（`kvm_logic`）は、映像の同期状態を `kvm_video_sync_state_t`（`UNKNOWN` / `NO_SIGNAL` / `LOCKED`。`components/kvm_logic/include/kvm_logic.h`）として受け取る。HDMI 担当は、**P5 の前に**、次の関数を `csi_video_source` に用意する（名前と意味を固定する。実装は P5）。

```c
// 現在の映像の同期状態。ブロックしない。どのタスクからも呼べる。
kvm_video_sync_state_t csi_video_source_get_sync_state(void);
// 取り込み中の解像度。LOCKED のときだけ有効（それ以外は 0）。
void csi_video_source_get_mode(uint32_t *width, uint32_t *height);
```

**一貫した読み出し**: `get_sync_state()` と `get_mode()` は別の呼び出しなので、2 回の間に状態が変わりえる（`LOCKED` を読んだあとに幅・高さが 0 になる、など）。KVM 側が状態と解像度を**同じ時点の値**で必要とするときは、次の 1 回の呼び出しを使う（実装は、タスク間の共有値を、**待ち合わせなし**で一貫して読める形にする。例: 書き手が更新の前後でシーケンス番号を増やし、読み手は番号が一致するまで**回数に上限をつけて**読み直す（上限に達したら、最後に確実に読めた値か、`UNKNOWN` を返す）。**クリティカルセクションやミューテックスは使わない**: ESP32-P4 は 2 コアで、別コアが保持していると取得を待つので、「ブロックしない」と両立しない）。

```c
typedef struct {
    kvm_video_sync_state_t state;
    uint32_t width;   // state が LOCKED のときだけ有効（それ以外は 0）
    uint32_t height;
} csi_video_status_t;
// 状態・幅・高さを同じ時点で返す。ブロックしない。どのタスクからも呼べる。
void csi_video_source_get_status(csi_video_status_t *out);
```

#### 提供元（`video_status`、C-6a）

KVM 側が、映像ソースの種類（CSI、テストパターン、将来の別ソース）を知らなくて済むように、映像の状態は**映像ソースに依存しない「提供元」**に集める（`components/video_status`、純 C、IDF 非依存。テストと結果は `docs/VIDEO_STATUS_TESTS.md`）。

```c
typedef struct { kvm_video_sync_state_t state; uint32_t width, height; } video_status_t;  // csi_video_status_t と同じ並び
typedef void (*video_status_get_fn)(void *ctx, video_status_t *out);
void video_status_set_provider(video_status_get_fn fn, void *ctx);  // NULL で既定（提供元なし）に戻す
void video_status_get(video_status_t *out);                          // 既定は UNKNOWN / 0 / 0。out が NULL でも落ちない
```

- **映像ソースは、自分の状態を `video_status_set_provider()` で登録する**（`csi_video_source_get_status` と同じ意味の関数を渡す。CSI は `main.c` の小さなアダプターで `csi_video_status_t` を `video_status_t` に写す。`test_pattern_source` は、切り替えられる偽の状態 `test_pattern_source_get_status` / `test_pattern_source_set_status` を持つ。既定は `LOCKED`、640x480）。
- **KVM 側（`kvm_service` -> `kvm_ctrl` -> `kvm_logic`）は、`video_status_get()` だけを読む**。
- **登録は、読み手のタスクを起動する前に、1 回だけ**。読み手（`kvm_service` のタスクなど）はロックしない。提供元は ctx と fn を 1 つの構造体にして持ち、書き込みは起動前の 1 回の代入だけ（起動後の取り替えは禁止）。**`kvm_service_start` は、映像ソースの登録の後に呼ぶこと**（A-9）。
- `video_status_get()` は、提供元の値を検査して直す: 範囲外の `state` は `UNKNOWN`、`LOCKED` で `width` / `height` のどちらかが 0 なら `UNKNOWN`、`LOCKED` 以外は `width = height = 0`、提供元が `out` を書かなければ `UNKNOWN`。不整合な値を KVM に渡さない。
- 提供元がなければ（登録前、CSI の初期化に失敗、など）`UNKNOWN`。`kvm_logic` は、`UNKNOWN` では切替の映像待ちをタイムアウト（`switch_video_sync_timeout_ms`）まで続けてから完了し、idle の ATX は映像に関係なく受理される（`docs/VIDEO_STATUS_TESTS.md` 2 章）。
- クライアント（ブラウザ）への通知の方法は、このインターフェースの範囲外（C-6b）。

### 1.4 P7（H.264 低帯域モード）による映像の契約の拡張（`docs/VIDEO_TRANSPORT.md` §9）
**既定は変わらない**（`VIDEO_CODEC_H264_ALLOWED = n`、`CSI_H264_ENABLE = n`）。MJPEG だけのソース（`test_pattern_source`、いまの `csi_video_source`）は、**変更なしで動く**。

```c
typedef enum { VIDEO_CODEC_MJPEG = 0, VIDEO_CODEC_H264 = 1 } video_codec_t;   // 0 = MJPEG（足す前のコードが、そのまま動く）
#define VIDEO_FRAME_FLAG_KEY 0x01u                                            // キーフレーム（H.264 の IDR）。JPEG は、どのフレームも自己完結なので、commit が KEY を付ける
typedef struct { ...既存...; uint8_t codec; uint8_t flags; } video_frame_t;   // 末尾に足す
typedef struct { size_t size; uint32_t width, height; uint64_t timestamp_ms; video_codec_t codec; uint8_t flags; } frame_hub_commit_info_t;
void frame_hub_commit_ex(frame_hub_t *hub, video_frame_t *frame, const frame_hub_commit_info_t *info);   // 既存の frame_hub_commit は、codec = MJPEG、flags = KEY で、これに写す
struct video_source_t { ...既存（name, start, stop, ctx）...;
    uint32_t supported_codecs;                                         // ビットマスク（1u << VIDEO_CODEC_*）。0 = MJPEG だけ
    int  (*set_codec)(const video_source_t *, video_codec_t codec);    // 0 = 受理。非同期（次に publish するフレームから効く）、ブロックしない、複数回呼んでよい。NULL = MJPEG だけ
    void (*request_keyframe)(const video_source_t *);                  // 次のフレームを IDR にする。ブロックしない、複数のタスクから呼んでよい。NULL = MJPEG だけ
};
```

- 足すのは**末尾だけ**（位置指定の初期化 `{name, start, stop, ctx}` が、そのまま通る。足した分は 0 / `NULL`）。
- **HDMI 担当が作るもの**（P7 の後半）: `csi_h264`（PPA の `RGB888 → YUV420` + `esp_h264` の HW エンコーダ）、`csi_video_source` の `set_codec` / `request_keyframe`、IDR の周期（`CSI_H264_GOP`）、**公開の失敗・サイズ超過のときに、自分で次を IDR にする**こと。フレームは `frame_hub_commit_ex` で出す（H.264 は `codec = VIDEO_CODEC_H264`、IDR に `VIDEO_FRAME_FLAG_KEY`）。
- **配信側（Claude）が作るもの**: `video_codec_policy`（コーデックを決める）、`ws_video_core` のキーフレーム待ち、`web_server` の `?accept=h264`、ビューアの WebCodecs。映像ソースに、コーデックの切替と IDR を**頼むだけ**で、エンコーダの中身は知らない。

## 2. Kconfig の名前空間

| 接頭辞 | 担当 | 例 |
|---|---|---|
| `TC358743_*`、`MIPI_PHY_*`、`CSI_*`（`CSI_H264_*` を含む）、`VIDEO_SOURCE_*`、`JPEG_*` | **HDMI 担当** | `TC358743_RESET_GPIO`、`MIPI_PHY_POWER_ENABLE`、`CSI_*` |
| `KVM_BOARD_*` | **Antigravity（A-9）** | `KVM_BOARD_ENABLE`、`KVM_BOARD_GPIO_*`、`KVM_BOARD_HARD_MAX_*` |
| `WEB_SERVER_*`、`NET_ETH_*`、`OLED_*`、`KVM_*`（`KVM_BOARD_*` を除く）、`ATX_*`、`HID_*`、`FRAME_HUB_*`、`VIDEO_CODEC_*` | **Claude** | `WEB_SERVER_WS_MAX_CLIENTS`、`NET_ETH_INIT`、`VIDEO_CODEC_H264_ALLOWED` |
| `SD_*`、`USB_MSC_*`、`USB_DEVICE_*` | **実機担当（Antigravity）** | `SD_FREQ_KHZ`、`USB_MSC_ENABLE`、`USB_DEVICE_VBUS_SENSE_GPIO` |
| `ISO_*` | **Claude**（ISO の仮想メディアの API とロジック。`docs/ISO_MOUNT_DESIGN.md`） | `ISO_ENABLE`、`ISO_UPLOAD_CHUNK_KB` |

- 他の担当の接頭辞の項目は、**変更しない**（必要なときは、その担当に依頼する）。**例外**: Issue に「この Issue に限り変更してよい」と、範囲を明記したものだけ（例: #69 は、実機を共有しているため、Antigravity が `ws_video_core`、`web_server.c` の WS 送信まわり、`WEB_SERVER_*` の Kconfig を変更してよい。PR は Claude がレビューする）。
- **接頭辞が重なるときは、長い方を優先する**（例: `KVM_BOARD_*` は実機担当、それ以外の `KVM_*` は Claude）。
- `FRAME_HUB_*` は Claude 担当だが、映像の大きさに依存するので、HDMI 担当が値の変更を提案してよい（上の 1.2）。
- 無効な Kconfig の bool は未定義になる。`main.c` で `if (CONFIG_X)` を使うときは、`#ifndef CONFIG_X / #define CONFIG_X 0 / #endif` を足す（既存の書き方に合わせる）。

## 3. 共有ファイル

| ファイル | 規則 |
|---|---|
| `main/main.c` | 自分の担当の初期化のブロックを、**小さな差分で**足す（`#if` か `if (CONFIG_X)` で囲む）。ほかの担当のブロックは変更しない |
| `main/Kconfig.projbuild` | 自分の接頭辞の項目だけを足す。既存の項目の並べ替えをしない |
| `main/CMakeLists.txt` | `REQUIRES` に、自分のコンポーネントを足すだけ（**足し忘れると idf-build が落ちる**） |
| `test/host/CMakeLists.txt` | 自分のコンポーネントの登録だけを、既存の書き方に合わせて足す |
| `sdkconfig.defaults` | 自分の接頭辞の既定だけを足す。`CONFIG_ESP_REV_*` などの全体の設定は、Claude に相談 |
| `docs/HW_VERIFY.md` | 自分の担当の章（HDMI 担当: E、D の映像関連）だけを書き換える。実機の測定は、「測定値 + 条件 + 日付」まで書く |
| `docs/PLAN.md`、`docs/HANDOFF.md`、`CLAUDE.md` | **Claude が更新する**。変更が必要なときは、Issue か PR のコメントで依頼 |

## 4. 変更のしかた

1. 契約を変えたい担当は、Issue を立てる（ラベル `contract`）。
2. 双方が合意したら、変更の PR を出す（本文に「契約の変更」の節）。
3. マージは、オーナーの指示で行う。

## 5. 入力: `hid_logic`（Claude）→ USB（Antigravity）

Issue #84（C-4）と #89（A-8）の境界。**`hid_logic` は純 C で、USB を知らない。** USB への出力は、**シンク**（`hid_sink_t`）を通して、Antigravity の `components/usb_hid`（TinyUSB）が実装する。Kconfig の接頭辞: `HID_*` = Claude、`USB_DEVICE_*` = Antigravity。

### 5.1 レポートの型（`components/hid_logic/include/hid_report.h`）

```c
#define HID_ABS_MAX 32767           // 絶対ポインタの座標は 0..32767（論理最大値）

typedef struct {                    // ブートキーボードのレポート（USB 上は 8 バイト: modifiers, 0x00, keys[0..5]）
    uint8_t modifiers;              // bit0 LCtrl, 1 LShift, 2 LAlt, 3 LGUI, 4 RCtrl, 5 RShift, 6 RAlt, 7 RGUI
    uint8_t keys[6];                // HID Usage（Keyboard/Keypad Page 0x07）。0 = なし。7 個以上のときは全部 0x01（ErrorRollOver）
} hid_kbd_report_t;

typedef struct {                    // 絶対ポインタ
    uint8_t  buttons;               // bit0 左, bit1 右, bit2 中（ボタンの状態は絶対・相対で共通の 1 組。種別が切り替わるときは下の規則）
    uint16_t x, y;                  // 0..HID_ABS_MAX
    int8_t   wheel;                 // -127..127
} hid_abs_report_t;

typedef struct {                    // 相対ポインタ（ブートマウスと同じ int8）
    uint8_t buttons;
    int8_t  dx, dy;                 // -127..127（大きい移動は hid_logic が複数のレポートに分ける）
    int8_t  wheel;
} hid_rel_report_t;
```

USB の記述子（レポート ID、インターフェースの分け方、ブートプロトコル、列挙）は **Antigravity が決める**。ブートキーボードは、BIOS のために **ブートインターフェース（レポート ID なし）**にすること（`docs/HANDOFF.md` 3 章）。

### 5.2 シンク

```c
typedef struct {
    void *ctx;
    bool (*ready)(void *ctx);                                  // ホストが列挙済みで、送れる状態か
    bool (*send_keyboard)(void *ctx, const hid_kbd_report_t *r);
    bool (*send_abs)(void *ctx, const hid_abs_report_t *r);
    bool (*send_rel)(void *ctx, const hid_rel_report_t *r);
} hid_sink_t;
```

規則（**シンクを実装する側が守る**）:
- **ブロックしない。** 送れなければ **すぐ `false`** を返す（未列挙、エンドポイントが使用中、サスペンド）。待たない（最悪でも数 ms）。`hid_logic` の呼び出しは、`httpd` のタスクの中で、ミューテックスを持ったまま行われる。
- **シンクの中から `hid_logic` を呼ばない**（デッドロックを避ける）。
- `true` は「USB のエンドポイントのバッファに積んだ」こと。ホストが読んだことまでは求めない。

規則（**`hid_logic` が守る**）:
- **キーボードとボタンは「状態」**。`send_*` が `false` を返したら、**状態を保持し、次の `tick` で最新の状態を再送する**（押しっぱなし・離しの取りこぼしを出さない）。
- ポインタの移動は、**絶対は最新の位置だけ**、**相対は未送信の移動量を積算して（±32767 に飽和）、`int8` に分割して**送る。
- **ポインタの種別（絶対 / 相対）が切り替わるとき**は、旧側のインターフェースへ **`buttons = 0` のレポートを先に送ってから**、新側へ送る（旧側のボタンが押されたまま残らないように。送れなければ次の `tick` で再送し、それまで新側へは送らない）。
- **ロールオーバー（ErrorRollOver）の判定は、修飾キーを除く通常キーの数**（修飾キーは `modifiers` のビット）。
- **`release_all`**（全キー・全ボタンを離したレポートを送る）を、次の場合に必ず行う: **操作者（所有者）の WS の切断**（`DENIED` で閉じた2つ目以降の接続など、所有者でない接続の切断では行わない）、ログアウト・セッション切れ、押しっぱなしのタイムアウト（`docs/WEB_API.md` 6 章）、USB の再列挙。

USB が列挙・再開したとき、Antigravity は **`hid_logic_on_usb_mounted()` を呼ぶ**（ホスト側のキー状態がリセットされているので、`hid_logic` は状態を全部離した状態にして、ゼロのレポートを送る）。

### 5.3 `hid_logic` の API（概要。詳細は Issue #84 と `hid_logic.h`）

```c
void hid_logic_init(hid_logic_t *h, const hid_logic_config_t *cfg, const hid_sink_t *sink);
// 入力 1 メッセージ（WS のバイナリ、docs/WEB_API.md 6 章）。戻り値は enum（OK / 無効 / 範囲外 / レート超過 / 所有者でない）
hid_result_t hid_logic_on_message(hid_logic_t *h, int owner_id, const uint8_t *msg, size_t len, uint64_t now_ms);
void hid_logic_tick(hid_logic_t *h, uint64_t now_ms);      // 再送、押しっぱなしのタイムアウト、積算した相対移動の送出
void hid_logic_release_all(hid_logic_t *h);
void hid_logic_on_usb_mounted(hid_logic_t *h);
// 操作の所有者は 1 つだけ（先着）。取れなければ DENIED
bool hid_logic_acquire(hid_logic_t *h, int owner_id);
void hid_logic_release_owner(hid_logic_t *h, int owner_id);   // 内部で release_all も行う
```

スレッド: **呼び出し側が 1 つのミューテックスで直列化する**（`hid_logic` 自体はロックしない）。

## 6. KVM 切替・ATX: `kvm_ctrl`（Claude）→ ボード HAL `kvm_board`（Antigravity）

Issue #85（C-5）と #88 などの A-9（ボード実装）の境界。**ホストで確かめられるのは、HAL より上（`kvm_logic`、`kvm_ctrl`、`kvm_api`、モック HAL）**。GPIO の実装と極性は、実機の配線が決まってから Antigravity が書く。Kconfig の接頭辞: `KVM_*`、`ATX_*` = Claude、`KVM_BOARD_*` = ボード担当（Antigravity）。

### 6.1 層

```
web_server ── kvm_service（IDF のタスク + ミューテックス）
                 └─ kvm_api（純 C: JSON の入出力、kvm_result_t → HTTP の対応）
                 └─ kvm_ctrl（純 C: kvm_logic と HAL の結線、安全な出力の順序、フォールト）
                        ├─ kvm_logic（純 C: 状態機械。既存）
                        └─ kvm_board_hal_t（関数ポインタ。実機: kvm_board、ホスト: モック）
```

### 6.2 `kvm_board_hal_t`（`components/kvm_board/include/kvm_board.h`）

HAL は**論理値だけ**を話す（GPIO の極性・番号は、ボード実装の中に閉じる。`TODO(hw-verify)`、A-9）。

> **2026-11-30: 下のコードは、段階 1・2（#186、#187）の後の現行の契約**（`KVM_BOARD_LINE_KVM` は削除済み。`KVM_BOARD_LINE_KVM_1..4` と `read_pc_led`）。詳細と決定の経緯は §6.5・§6.6。

```c
/* POWER と POWER_FORCE は同じ Ē（同じ物理線）を使うが、上限が違う（短押し / 長押し）。ボードは種別ごとに別の上限を強制する */
typedef enum {
    KVM_BOARD_LINE_POWER = 0, KVM_BOARD_LINE_POWER_FORCE, KVM_BOARD_LINE_RESET,
    KVM_BOARD_LINE_KVM_1, KVM_BOARD_LINE_KVM_2, KVM_BOARD_LINE_KVM_3, KVM_BOARD_LINE_KVM_4, /* 連続値。チャンネル = line - KVM_1 + 1 */
    KVM_BOARD_LINE_COUNT
} kvm_board_line_t;
#define KVM_BOARD_ERR_BUSY (-2)  /* read_pc_led: 線が有効。A0/A1 には触れていない */
#define KVM_BOARD_ERR_ADDR (-3)  /* read_pc_led: A0/A1 を元に戻せなかった（フォールト） */

typedef struct {
    void *ctx;
    /* A0/A1 を設定する（channel 1..4）。全 Ē が High（未選択）のときだけ呼ばれる。戻り値 < 0 は失敗 */
    int (*set_addr)(void *ctx, uint8_t channel);
    /* 線を有効（Ē を Low）にする。max_ms 後に、ボードのハードウェアタイマーが自動で解除する（ソフトのハングへの防御）。
     * max_ms は、**種別ごとの**ボード側のハード上限（KVM_BOARD_MAX_POWER_MS / _POWER_FORCE_MS / _RESET_MS / _KVM_MS）でクランプされる。
     * 0 や上限超えは、その種別の上限に丸める。物理線が同じ POWER と POWER_FORCE も、別々の上限を強制する。失敗は < 0 */
    int (*assert_line)(void *ctx, kvm_board_line_t line, uint32_t max_ms);
    /* 線を無効（Ē を High）にする。冪等。呼び出しは常に成功しなければならない（失敗するなら、ボードのフォールトとして上げる） */
    int (*release_line)(void *ctx, kvm_board_line_t line);
    /* 全線を無効にする（緊急。フォールト時、起動時、終了時） */
    int (*release_all)(void *ctx);
    /* KVM の LED の論理値（ビット 0..3 = ch1..4 が点灯）。LED の極性（実機は GPIO 直結の Active Low。2026-11-28）はボード側で吸収。失敗は < 0 */
    int (*read_led_mask)(void *ctx, uint8_t *mask);
    /* 映像の同期状態。kvm_ctrl_init は NULL を拒否する（ホストのモックは値を持つ）。
     * 実機では kvm_service が、この関数を video_status（1.3 の提供元）を読む関数に置き換えるので、
     * ボード側は実装しなくてよい（NULL でも UNKNOWN を返す関数でもよい） */
    kvm_video_sync_state_t (*video_sync)(void *ctx);
    /* チャンネル（1..4）の PC の PWR LED / HDD LED の点灯を読む（74HC4052 経由。省略可。NULL なら未配線）。契約は §6.6 */
    int (*read_pc_led)(void *ctx, uint8_t channel, bool *pwr, bool *hdd);
} kvm_board_hal_t;
```

**ボード側の義務**（A-9）:
1. **起動直後は、全 Ē が High（未選択）**。MCU のリセットで High-Z になっても、外付けの 10kΩ のプルアップでリレーが切れる前提を崩さない。
2. `assert_line` は、**同時に 1 本まで**（物理線が同じ POWER と POWER_FORCE も含め、どの種別の組でも 2 本目は失敗 < 0）。
3. 種別ごとのハード上限は、`kvm_logic` のハード上限（`KVM_ATX_HARD_MAX_POWER_MS` / `_FORCE_MS` / `_RESET_MS`）**以下**にする（`TODO(hw-verify)`）。ボード側は、ソフトの要求値を信用せず、タイマーで自動解除する。
4. `set_addr` は、**どれかの線が有効なら失敗**する（不変条件 4 の最後の砦）。
5. 値・極性・GPIO 番号は `TODO(hw-verify)`（`HW_VERIFY.md`）。推測で確定しない。

### 6.3 `kvm_ctrl`（`components/kvm_ctrl/include/kvm_ctrl.h`）

純 C。`kvm_logic` の出力を HAL に適用する。**1 回の `kvm_ctrl_tick(now_ms)`** で: LED と映像を読む → LED のビットマスクを `led_raw_state` に変換（**ちょうど 1 ビットなら `1..4`、無点灯は `0`、複数点灯は `0xFF`**）→ `kvm_logic_step` → 出力を**安全な順序**で適用する。

- **適用の順序**: ① 無効にすべき線を `release_line` → ② A0/A1 が変わるなら、**全線が High のときに** `set_addr` → ③ 新たに有効にする線を `assert_line`（種別は ATX の操作から決める: `press` → `POWER`、`force` → `POWER_FORCE`、`reset` → `RESET`、切替 → `KVM`。`max_ms` は、そのパルスの長さ + 余裕。ATX は `kvm_logic` のハード上限（`KVM_ATX_HARD_MAX_*`）で頭打ちにする。ボードが上限で丸める）。
- **線を有効にしてよい条件**（`kvm_ctrl` の防御）: 線を有効にするのは、**対応する受理済みの操作が実行中（pending）の間だけ**（切替 → `KVM`、`press` → `POWER`、`force` → `POWER_FORCE`、`reset` → `RESET`）。`kvm_logic` の出力が、対応する操作のない `e_*_low` を出したとき、2 本以上の `e_*_low` を同時に出したとき、**線を有効にする tick で A0/A1 も変わるとき**（セットアップ時間を守れない）は、HAL の失敗と同じく、`release_all` してフォールトをラッチする。
- **初期化**（`kvm_ctrl_init`）: ① `release_all` → ② 全線が High の状態で、`kvm_logic` の初期出力のアドレス（現在は `a0a1_channel = 1`）を `set_addr` で**必ず**設定する（ボードの実際のアドレスが違っても、論理の出力が変化しないので、差分適用では設定されない。これを省くと、LED が ch1 を示すとき、ATX が別の PC に届く）→ ③ 以後は差分適用。①か②が失敗したら、初期化の失敗として**フォールトをラッチ**して始まる。
- **HAL の失敗**（`< 0`。**例外: `read_pc_led` の `KVM_BOARD_ERR_BUSY`（-2）は、フォールトではない**（§6.6。今回の PC の LED の更新を飛ばすだけ。`KVM_BOARD_ERR_ADDR`（-3）は、フォールト）。`read_pc_led` の `-1`（読めない）も、フォールトにしない）: 即座に `release_all` → **フォールトをラッチ**（以降の要求は `hw_fault`）。**ラッチ後の `kvm_ctrl_tick` は、`kvm_logic_step` の出力を HAL に適用しない**（`set_addr` も `assert_line` も呼ばない。LED の読み取りが回復しても、状態機械が切替パルスなどを再開できないようにする）。`release_all` の再試行だけを続ける。`release_all` が失敗しても、ラッチは変わらない。ラッチを解くのは、再起動だけ。
- **操作の記録**: 受理するたびに `op_id` を 1 つ進め、直近 1 件を `last_op`（種別、チャンネル、`pending` / `completed` / `aborted`）として保持する。結果は、`kvm_logic` の状態の遷移から決める（切替: `idle` に戻り `active == 目標` なら `completed`、それ以外は `aborted`。ATX: パルスが `atx_anomaly` なしで終われば `completed`、中断またはフォールトなら `aborted`）。
- **要求 API**: `kvm_ctrl_select(channel)`、`kvm_ctrl_power(channel, action)`（いずれも `op_id` を返す）。前者は `unknown` のとき `UNKNOWN_STATE` を返す（現在の `kvm_logic` は `unknown` での切替要求を `SWITCHING` で返すので、`kvm_ctrl` が先に区別する）。後者は、パルス長を**サーバーの設定**から決めて `kvm_logic_request_atx` を呼ぶ。`channel` の照合は `kvm_logic` の中で行う。
- **ソフトのクールダウン**: ATX 操作が**終わった**（完了または中断した）後 `ATX_MIN_INTERVAL_MS`（`TODO(hw-verify)`、既定は保守的な値）が経つまで、次の ATX を `COOLDOWN` で拒否（マウス連打、フォームの二重送信を防ぐ）。起点を「受理」ではなく「終了」にするのは、強制断のような長いパルスの直後に、次の操作が受理されないようにするため。操作の実行中は `busy` で拒否されるので、`cooldown_ms` は 0（クールダウンは終了の tick から数え始める）。フォールトによる中断では数えない（どうせ要求は `hw_fault` で拒否される）。
- **時刻**: `kvm_ctrl_tick(now_ms)` の `now_ms` は単調増加の `uint64_t` ミリ秒（同じ値の繰り返しは許す）。**巻き戻ったら**、`kvm_logic` の経過時間（符号なしの引き算）が巨大になってセットアップ時間などが一瞬で満了するので、HAL の失敗と同じく、`release_all` してフォールトをラッチする。要求 API（`kvm_ctrl_select` / `kvm_ctrl_power`）は `now_ms` を取らず、クールダウンの判定には**直近の `tick` の `now_ms`** を使う（`KVM_TICK_MS` の分だけ粗い）。
- **PC の LED の周期読み出し**（2026-11-30。Issue #180。`docs/WEB_API.md` 7.1 の `pc_led`）: `kvm_ctrl_tick` の末尾で、`kvm_ctrl_config_t.pc_led_poll_ms`（0 = 読まない。既定 0。`kvm_service` が Kconfig `KVM_PC_LED_POLL_MS`、既定 1000 で設定）ごとに、チャンネル 1→2→3→4 の順に **1 回に 1 チャンネル**、`kvm_ctrl_read_pc_led` で読む。値は `kvm_ctrl_get_status` の `pc_led[]`（`valid` / `pwr` / `hdd` / `age_ms`）に出る。**読む条件は `kvm_ctrl_read_pc_led` と同じ**（IDLE、線が有効でない、pending の操作がない。そうでなければ HAL を呼ばず、間隔も順序も進めず、次の tick で再試行）。ボードの `BUSY` も同じ（再試行）。`READ_FAILED` は、そのチャンネルの値を無効にして、次のチャンネルへ進む。`ERR_ADDR` はフォールト（tick が `ERR_FAULT` を返す）。フォールト後は読まない。HAL の `read_pc_led` が NULL なら、`pc_led` は `null`。
- **スレッド**: 呼び出し側が 1 つのミューテックスで直列化する（`kvm_ctrl` 自体はロックしない）。`kvm_service` が、`tick` 用のタスク（周期 `KVM_TICK_MS`、`TODO`: 既定 20）で回す。

### 6.4 Antigravity への依頼（A-9）
- 実機の `kvm_board_hal_t` 実装（GPIO、LED の極性、ハードウェアタイマーの自動解除）。**ハード構成が変わった経緯は §6.5、現行の契約は §6.2 と §6.6。****このインターフェースに合意できるか**を、Issue #85 のコメントで回答してほしい。変えたい点（例: 自動解除を `gptimer` ではなく別の手段にする）があれば、`contract` ラベルの Issue で。
- **`kvm_service_start(const kvm_board_hal_t *hal)`（`components/kvm_service/include/kvm_service.h`）の呼び出し元は A-9**（実機の HAL ができたら `main/main.c` から呼ぶ）。C-5b の時点では呼ばれないので、`web_server` の KVM / ATX の API は 503 `not_ready` を返す。HAL の `ctx` は起動後もずっと有効であること。パルス長・間隔・余裕・tick 周期は Kconfig（`ATX_*`、`KVM_*`）で、値はすべて `TODO(hw-verify)`。
- **`video_sync` は実装不要**（C-6a）。`kvm_service_start` は、渡された HAL を内部にコピーして、`video_sync` だけを `video_status_get()` の `state` を返す関数（`video_status_hal_sync`）に置き換えてから `kvm_ctrl_init` に渡す。映像の状態は、映像ソースが `video_status_set_provider()` で登録する（1.3）。**`kvm_service_start` は、映像ソースの登録（`main.c` の映像ソースのブロック）より後に呼ぶ**（登録は読み手のタスクの起動前に 1 回だけ、という規則のため）。
- それまで、ホストでは**モック HAL**（`test/host/kvm_board/`）で検証する。モックは、上の「ボード側の義務」の 2 と 4 も再現し、`kvm_ctrl` が不変条件に反した順序で呼ばないことをテストで固定する。

### 6.5 ハード構成の変更の影響（2026-11-28、Issue #180。決定は §6.6）

オーナーの回路図（`docs/HANDOFF.md` 3.2、`docs/WIRING.md` §6.4）で、ハードが次のように変わった。**移行前の（2026-11-28 時点の）§6.2 の HAL は**旧構成（ĒKVM をデコーダの 3 つ目の区画で駆動し、`set_addr` が KVM の押下先も決める）を前提にしていた。**そのまま実装すると、この回路では動かなかった**。この節は、その移行前の記録で、現行の契約は §6.2 と §6.6（段階 1・2 は #186・#187 でマージ済み）。契約をどう変えるかは、`contract` ラベルの Issue で合意してから、このファイルと `kvm_board.h`、ホストのモックを同時に直す（§4）。

| 変更 | 影響を受ける契約・実装 | 論点（案。決めていない） |
|---|---|---|
| **KVM のボタンが 4 本の GPIO（オープンドレイン）の直結になった**（ĒKVM は廃止） | `KVM_BOARD_LINE_KVM` と `assert_line(KVM, max_ms)` は、「どのチャンネルのボタンか」を持てない。`set_addr` は ATX のアドレスのためだけになる | `assert_line` に channel を足す、または `press_kvm_button(ctx, channel, max_ms)` を別に作る。「同時に 1 本まで」「ハードウェアタイマーで自動解除」の義務は、4 本のボタンにもそのまま掛ける |
| **ボタンは、High を出してはならない**（KVM が 3.3 V でプルアップ。押下 = 0 V） | `release_line` の実体が「High を出す」ではなく「**High-Z（入力）に戻す**」になる | 起動中・リセット中は、全ボタンを High-Z にする（義務 1 に追加） |
| **KVM の LED が、フォトカプラなしの GPIO 直結の Active Low になった** | `read_led_mask` の極性の吸収（ボード側の義務）。消灯時の電圧（High か High-Z か）は未確認（`HW_VERIFY` A6）。High-Z なら、内部プルアップが要る | 内部プルアップの有無は実測で決める。**入力が浮いているとき、無点灯（`0`）か `UNKNOWN` かの扱い**を、`kvm_ctrl` の `led_raw_state` と合わせる |
| **PC の PWR/HDD LED の読み出しが増えた**（74HC4052 経由、GPIO 入力 2 本） | HAL に、PC の LED を読む関数がない | `read_pc_led(ctx, channel, *pwr, *hdd)` のような関数を足す案。**A0/A1 を ATX と共有する**ので、ATX のパルス中や `set_addr` の途中で読むと、別のチャンネルの値になる（読む条件を決める）。Web の表示への出し方（`WEB_API.md`）は、別の決定 |
| **74HC139 が 1 個になった**（ĒPWR/ĒRST の 2 本） | 「Ē は 3 本」と書かれた箇所（HANDOFF 3.2 は直した。コードのコメント、テストの説明は未確認） | `kvm_board.h`、モック、`docs/KVM_*_TESTS.md` に旧構成の記述が残っていないかを確認する |
| **空き GPIO が残らない**（直接 GPIO 14 本） | 将来の信号の追加 | MCP23017 の予備を使う。**ATX や KVM のボタンの安全に関わる信号は、エキスパンダに置かない**（`PLAN.md` 4.4） |

**逆給電**（KVM が通電し ESP が無電源のとき、KVM のプルアップが GPIO に掛かる恐れ）は、**運用で避ける**（オーナー決定 2026-12-01、Issue #188。`docs/WIRING.md` §6.4: ESP を先に入れ、KVM を後に入れる）。ファームの契約には影響しない（Antigravity の確認: ハードウェアだけで完結する対策なら、`kvm_board_hal_t` の変更は不要。ソフトで制御する GPIO を増やす案は、空き GPIO が 0 本のため採らない）。

### 6.6 確定した契約（2026-11-29、Issue #180。Antigravity の合意案を採用）

§6.5 の論点に、次のとおり決める。**移行は、ビルドを壊さない 2 段階で行う**（`KVM_BOARD_LINE_KVM` を先に消すと、これを使う `kvm_ctrl`・モック・ドライバのビルドが壊れる）:
   1. **段階 1（Claude、C-5。2026-11-29 に #186 でマージ済み）**: `kvm_board.h` に `KVM_BOARD_LINE_KVM_1..4` と `read_pc_led` を**足す**（`KVM_BOARD_LINE_KVM` は、移行のあいだ**残す**。非推奨）。`kvm_ctrl`・モック・ホストテストを、`KVM_1..4` と `read_pc_led` に移す。ドライバは、まだ `KVM_1..4` を知らないので、`line_to_gpio` が `-1` を返し、`assert_line(KVM_n)` は失敗（< 0）する。**これは安全側**（ボタンは押されない。この回路に繋ぐ前提では、ドライバの対応が終わるまで `KVM_BOARD_ENABLE=y` にしない。§6.5・`hardware/kicad/README.md`）。`read_pc_led` は、ドライバが `NULL` のままなら「未対応」になる（HAL 構造体の初期化は、ゼロ埋めであること）。
   2. **段階 2（Antigravity、A-9。2026-11-30 に #187 でマージ済み。私が独立に確認: ホストテスト 130/130、`kvm_board_logic` の変異テスト 72/72、`kvm_ctrl` の変異テスト 265 件〔等価 12 件を除き全部殺した〕）**: ドライバ・Kconfig・IRAM 検査を、`KVM_1..4`（オープンドレイン）と `read_pc_led` の実装に更新し、**`KVM_BOARD_LINE_KVM` を削除**する。旧構成の記述（Kconfig の `KVM_BOARD_GPIO_E_KVM` など）も、この PR でまとめて直す。

1. **KVM のボタンは、線 4 本に展開する**: `KVM_BOARD_LINE_KVM` を廃止し、`KVM_BOARD_LINE_KVM_1`、`_2`、`_3`、`_4`（**連続した値**。チャンネル = `line - KVM_BOARD_LINE_KVM_1 + 1`）にする。`assert_line` / `release_line` / `release_all` の形は変えない。
   - **同時に有効にできる線は、ATX と KVM を合わせて 1 本まで**（既存の義務 2 のまま）。ハードウェアタイマーの自動解除も、既存の単一タイマーで、**KVM_1..4 のすべてに `KVM_BOARD_MAX_KVM_MS` の上限**を掛ける。
   - **`kvm_ctrl` が、どのボタンかを決める**: 切替のパルス（`e_kvm_low`）のとき、`kvm_logic` の `a0a1_channel`（= 押す先のチャンネル。`SWITCH_WAIT_SETUP` で `target_channel` に設定される。タイムアウト後の戻し（`SWITCH_REVERT_SETUP`）は、A0/A1 を戻すだけで、ボタンは押さない）を使い、`KVM_BOARD_LINE_KVM_1 + a0a1_channel - 1` を `assert_line` する。`kvm_logic` は変えない。
2. **ボタンは、High を出さない**: `assert_line(KVM_n)` = オープンドレインで Low（押下）。`release_line(KVM_n)` と `release_all` = **High-Z**（離す）。**起動時、リセット時、フォールト時は、全ボタンが High-Z**（`GPIO_MODE_OUTPUT_OD`。レベルを High-Z にしてから、モードを設定する）。出力できないピン（JTAG の GPIO2〜5、リセット直後に入力が有効な GPIO32・33 など）の拒否は、ボタンにも掛ける。`TODO(hw-verify)`: オープンドレインで、KVM 側の 3.3 V のプルアップに High を駆動しないこと。
3. **KVM の LED（4 本、GPIO 直結、Active Low）**: `read_led_mask` の形は変えない。**極性は Active Low（`KVM_BOARD_LED_POLARITY_ACTIVE_LOW`）**。消灯時の端子が High-Z なら、内部プルアップ（`KVM_BOARD_LED_INPUT_PULLUP`、既定 n）が要るかは、実測（`HW_VERIFY.md` A6）で決める。**浮いた入力を、ソフトで「無点灯」と決めつけない**: A6 の実測とプルアップの有無が決まるまで、`KVM_BOARD_ENABLE=y` にしない。
4. **PC の PWR LED / HDD LED の読み出し（74HC4052）**: HAL に、省略可の関数を足す。

```c
#define KVM_BOARD_ERR_BUSY  (-2)  /* 線が有効（または読み出せない状態）。A0/A1 には触れていない。今回の更新を飛ばす */
#define KVM_BOARD_ERR_ADDR  (-3)  /* A0/A1 を元のアドレスに戻せなかった。呼び出し側は、フォールトとして扱う */
/* チャンネル（1..4）の PC の PWR LED / HDD LED の点灯を読む。NULL なら、未配線（kvm_ctrl は「未対応」を返す）。
 * 失敗は < 0（-1 = 読めない。A0/A1 は元に戻っている）。 */
int (*read_pc_led)(void *ctx, uint8_t channel, bool *pwr, bool *hdd);
```

   - **A0/A1 は、ATX の 74HC139 と、この 74HC4052 で共通**。ボードは、**どの線も有効でないとき（`has_active_line == false`）だけ**、A0/A1 を `channel` に変え、74HC4052 の整定を待って読み、**読み終わったら（成功でも失敗でも）A0/A1 を、直前に `set_addr` で設定したアドレスに戻す**。戻せなければ `KVM_BOARD_ERR_ADDR`。**線が有効なら、A0/A1 に触れず `KVM_BOARD_ERR_BUSY`**。この間、全 Ē は High のまま（不変条件 4）。
   - **ATX の切替の途中（`kvm_logic` が `IDLE` でない間）は、`kvm_ctrl` が `read_pc_led` を呼ばない**（`kvm_logic` が A0/A1 を設定してセットアップを待つ間に、読み出しがアドレスを変えて、別のチャンネルの PC の電源を押すことを防ぐ）。呼ぶのは、`kvm_ctrl` の関数を、`kvm_service` の同じミューテックスの下で。
   - 極性は、フォトリレーの接点が閉じる（LED 点灯）と、GPIO が High になる配線（3.3 V → 接点 → GPIO、4.7 kΩ で GND）から **Active High と想定**。Kconfig で選べるようにし、`TODO(hw-verify)`（C4）。
   - Web API・画面への出し方（`WEB_API.md`）は、別の決定とする（このバージョンでは、HAL と `kvm_ctrl` までを決める）。
5. **旧構成の記述**: `components/kvm_board/`、Kconfig（`KVM_BOARD_GPIO_E_KVM` の説明の「74HC139#2」など）、`idf-build-kvm-board` の IRAM 検査、ドライバのホストテストの「74HC139 ×2 / ĒKVM / フォトカプラ」の記述は、段階 2 の PR で、まとめて直す（`kvm_ctrl` とそのテストとモックは、段階 1 で直す）。

**ボード側の義務（§6.2 を、次のとおり読み替える）**: 義務 1 の「全 Ē が High」に、「**全ボタンが High-Z**」を加える。義務 2 の「同時に 1 本」は、KVM_1..4 を含む。義務 4（`set_addr` は、どれかの線が有効なら失敗）は変えない。義務 6（新）: **`read_pc_led` の A0/A1 の扱い（上）を守る**。

### 6.7 表示中の PC の LED と電源操作の、リアルタイム表示（2026-11-30、Issue #195）

画面の「PC 操作」バー（`docs/WEB_API.md` §6 の `0x83` KVM_STATE）のために、**表示中の PC（`active_channel`）の PC の LED を、アドレスを切り替えずに、高速に読む**。表示中の PC は、ATX の A0/A1 が、すでにその PC を向いている（ATX は KVM の LED に追従する）ので、74HC4052 の選択を変えずに読める。

1. **`read_pc_led` の契約の追加（§6.6 の 4）**: `channel` が、**直前に `set_addr` で設定したアドレスと同じ**とき、ボードは **A0/A1 に触れず、整定を待たず、線が有効でも読む**（`KVM_BOARD_ERR_BUSY` を返さない。ATX のパルス中も読める）。それ以外のチャンネルは、§6.6 のとおり（線が有効なら BUSY、読み終えたらアドレスを戻す）。**§6.6 の「線が有効なら BUSY」を守る旧ドライバは、同じチャンネルでも BUSY を返す**。`kvm_ctrl` は、BUSY を「今回は読めなかった」として扱うので、**旧ドライバでも安全**（表示が、パルス中だけ更新されない）。
2. **`kvm_ctrl`（Claude）**: 設定 `pc_led_active_poll_ms`（Kconfig `KVM_PC_LED_ACTIVE_POLL_MS`、既定 50、`0` = 無効）ごとに、**`board_addr` のチャンネルを読む**。`kvm_logic` の状態、pending の操作、有効な線に関係なく読む（アドレスが変わらないため）。フォールト中は読まない。**BUSY のとき**（旧ドライバが、同じチャンネルでも線が有効なら返す）は、値を更新しない（古い値は `age_ms` で分かる。フォールトにしない）。**読めなかったとき**（`-1` など）は、そのチャンネルを無効にする（周期読み出しと同じ）。ほかのチャンネルの周期読み出し（`pc_led_poll_ms`）は、従来どおり（`board_addr` のチャンネルは、高速の読み出しが担当するので、周期読み出しでは飛ばす）。値は、状態 API の `pc_led` に入る。
3. **`kvm_api_encode_ws_event`（Claude。純 C。`components/kvm_api`）**: `kvm_ctrl_status_t` から、`WEB_API.md` §6 の 12 バイトを作る（`size_t kvm_api_encode_ws_event(const kvm_ctrl_status_t *st, bool ready, uint8_t out[KVM_API_WS_EVENT_LEN])`、`KVM_API_WS_EVENT_LEN` = 12）。`pc_led_valid` は、`active_channel` の LED が **500 ms 以内**（`KVM_API_WS_EVENT_STALE_MS`）に読めたとき。ホストテストと変異テストの対象。
4. **IDF の接着（A-16、Antigravity。実機の確認つき）**:
   - `kvm_service`: tick ごとに、状態を 12 バイトにして、**前回と違えば**、登録された通知関数を**ミューテックスの外で**呼ぶ（`void kvm_service_set_event_notify(void (*cb)(void))`）。`bool kvm_service_get_ws_event(uint8_t out[12])` で、現在の 12 バイトを返す（ミューテックスは `KVM_LOCK_TIMEOUT_MS` まで。取れない、または未起動なら `ready = 0` のイベントを返す）。
   - `web_server`: 通知関数で、`ws_input_task` を起こす（`xTaskNotifyGive`。映像の `web_server_notify_video_frame` と同じ流儀）。`ws_input_task` は、**操作者の接続だけに** `httpd_ws_send_frame_async`（バイナリ 12 バイト）で送る。送信の失敗で接続を閉じない（次の変化で再送。1 秒ごとの再送もある）。最短 20 ms 間隔。
5. **画面（Claude）**: 「PC 操作」バー（`active_channel` の PWR/HDD LED、電源・リセット・強制断、切替）。`0x83` を受けて更新し、3 秒来なければ、状態 API のポーリングに切り替える。**LED の極性は暫定**と表示する。強制断は長押しか 2 段階の確認。
6. **遅延の確認（実機。Antigravity）**: LED が変わってから、画面に出るまでを測る（目標: 100 ms 未満）。結果は `HW_VERIFY.md` に記録する。

**ATX の安全**: この変更は、ATX の出力（Ē）と A0/A1 を、**一切変えない**（入力の読み出しだけ）。不変条件 4（A0/A1 は全 Ē が High のときだけ変える）に影響しない。

## 7. ISO の仮想メディア: 純 C（Claude）→ SD・USB・HTTP の結合（Antigravity）

設計の全体は `docs/ISO_MOUNT_DESIGN.md`、HTTP の API は `docs/WEB_API.md` §8。**純 C の部品は IDF のヘッダーに依存せず、I/O・時刻・乱数・SHA-256 は、`components/iso_seams/include/iso_seams.h`（宣言だけ。C-9 の成果物）の関数ポインタで注入する**。実機側（Antigravity）は、これらを実装して渡す。Kconfig の接頭辞は、純 C と API が `ISO_*`（Claude）、SD と USB が `SD_*`、`USB_MSC_*`（Antigravity）。

### 7.1 層

| 層 | 担当 | 内容 |
|---|---|---|
| `iso_api`、`iso_catalog`、`iso_upload`、`iso_media`、`iso_extent`、`mmc_scsi`、`msc_bot`（純 C） | Claude（C-10〜C-13） | 要求の検査、メタデータ、受信の状態機械、仮想ドライブの状態、CD のブロック → SD のセクタ、CD-ROM の SCSI コマンド（**全コマンド**）、BOT の状態機械 |
| `iso_blockdev_t`、`iso_fs_t`、`iso_clock_t`、`iso_sha256_t`、`iso_random_t`、`iso_sd_status_t`（実装） | Antigravity（A-13。SHA-256 と乱数は A-15） | SD の直接読み出し、FAT32 のファイル操作、時刻、SHA-256（mbedTLS）、乱数、`sd.state` の供給（SD の監視） |
| ワーカータスク（`iso_worker`）、ロック（`iso_op_mutex`、`iso_state_mutex`、`sd_io_lock`）、自前の diskio | Antigravity（A-13） | 長い処理の実行、排他（`ISO_MOUNT_DESIGN.md` §4） |
| MSC クラスと `iso_msc_task`、`mmc_scsi` への結線 | Antigravity（A-14） | **自前の BOT（`usbd_app_driver_get_cb` によるアプリのクラスドライバ、手段 1 確定 2026-11-19）**。**USB のタスクで SD を読まない**。**受け取った全ての CDB を `mmc_scsi_execute` に渡す**。記述子 |
| HTTP のハンドラー | Antigravity（A-15）+ Claude（C-12） | 受信 → バッファ → SD、`/api/v1/iso/*` の結線（ワイルドカードの URI 照合、`http_guard` の `PUT` / `DELETE`） |

### 7.2 シーム（`iso_seams.h` が正）
- **エラー**: `iso_err_t`（`ISO_ERR_NO_CARD`、`NO_SPACE`、`IO`、`NOT_FOUND`、`EXISTS`、`INVALID`、`TOO_FRAGMENTED`、`EPOCH`、`BUSY`、`NOMEM`、`UNSUPPORTED_FS`）。0 = 成功、負 = エラー。
- **`iso_blockdev_t`**（SD の 512B セクタの直接読み出し）: `sector_count`、`epoch`（**原子的な値。持ち主はこの実装**）、`epoch_bump`（SD の再初期化と `force_eject` が呼ぶ。どのロックの中からも呼んでよい）、`read_sectors(ctx, epoch, lba, n, out)`。**ブロックする**。**`sd_io_lock` を内部で取り、取った後で `epoch` を比べ、違えば `ISO_ERR_EPOCH`**。**書き込み用の関数はない**（イメージは読み取り専用）。
- **`iso_fs_t`**（FAT32）: `mount_info`（FAT32 か、クラスタの大きさ、全体と空き）、`mkdir`、`remove`、`rename`（宛先があると `ISO_ERR_EXISTS`。`import` だけ）、`stat`（`first_cluster` を含む）、`dir_open` / `dir_next` / `dir_close`、`open_for_write(append)`、`write`（順に追記だけ）、`sync`、`close`（失敗した `write` の後でも呼べる）、**`truncate(path, size)`**（`close` → 開き直し → `f_lseek` → `f_truncate`。ハンドル版はない）、**`overwrite(path, data, len)`**（作成、または先頭から上書きして同期。`meta.a/b` 用）、`open_for_read`、`read`、**`read_at(f, offset, buf, len, &got)`**（位置指定の読み出し: `f_lseek` + `f_read`。`open_for_read` のハンドルで使う。**同じハンドルで `read` と `read_at` を混ぜない（`read_at` の後の `read` の位置は未定義）**: 位置を保存して戻す実装は後ろ向きの seek になり、FatFs が 1 GiB パーツ（約 65536 クラスタ）のチェーンを毎回先頭からたどり直して、FINISH の SHA-256 の読み直しが極端に遅くなる。EOF は `*got < len`。FINISH と import の署名の確認と、SHA-256 の読み直しが使う。**読み取りのハンドルも、`close` で閉じる**）、**`get_extents`**（読み取りモードで開いて開始クラスタを得て閉じ、FAT32 のチェーンを自前で走査する。`CLMT` は使わない。走査の間は FatFs の volume mutex を持たない。設計 §3.1）。**パスは、ボリュームのルートからの絶対パス（`/iso/<id>/p000`）。最大 `ISO_PATH_MAX`（288。`/iso/import/` + 255 バイトの名前に足りる。切り詰めない）**。
- **`iso_clock_t`**（`now_ms`。単調増加）、**`iso_random_t`**（`next`）、**`iso_sha256_t`**（`state_size` と `init` / `update` / `final`。状態は呼び出し側が確保。**`final` は `int` を返す: 成功なら `ISO_OK`、失敗（PSA などのエラー）なら `ISO_ERR_IO`（C-14）。失敗のときの `out` は使わない（実装は 0 で埋めてよい）。純 C は `ISO_OK` 以外をすべて失敗として扱い、そのダイジェストを保存も比較もしない: `FINISH` は `incomplete`（`ISO_EV_FINALIZE_IOERR`。`finish` で再試行。逐次の状態は使い切ったので、全パーツを読み直す）にする。`init` / `update` は失敗を返さない（実装が内部で失敗を覚えて、`final` で `ISO_ERR_IO` を返してよい）**）、**`iso_sd_status_t`**（`sd.state`）。

### 7.3 MSC（USB）、`mmc_scsi`、`msc_bot`
- **標準の TinyUSB の MSC は、契約を満たさない**: `espressif/tinyusb 0.21.0~6` では `tud_msc_inquiry2_cb`（INQUIRY 種別 5 指定可）と `tud_msc_async_io_done` / `TUD_MSC_RET_ASYNC`（READ/WRITE(10) 非同期）が追加されたものの、残る 4 点（MODE SENSE(6) が 4 バイト固定ヘッダーのみ、READ FORMAT CAPACITY が固定形式、READ エラー時のセンスが「メディアなし」に上書き、READ(12) が非ストリーミング経路）により契約を満たせない（`ISO_MOUNT_DESIGN.md` §5.1）。**手段 1（`usbd_app_driver_get_cb` によるアプリのクラスドライバ + 純 C `msc_bot`）を採用確定**（2026-11-19）。**MSC の層は、受け取った全ての CDB（最大 16 バイト）を `mmc_scsi_execute` に渡し、その結果（データ、センス、ステータス）を、そのまま返す**。
- **`mmc_scsi_execute(ctx, cdb, cdb_len, dir, expected_len, out, out_cap, result)`**: `dir` と `expected_len` は、CBW の方向と `dCBWDataTransferLength`。`result` は `{status（GOOD / CHECK CONDITION）、sense{key, asc, ascq}、data_len、read{is_read, lba, blocks}}`。**READ(10)/READ(12) のときは、`data_len` は 0 で、`read` に範囲が入る**。**`msc_bot`（C-13）は、READ の転送長として `read.blocks × 2048` を `expected_len` と比べ、`data_len` を転送長の判定に使わない**（C-13 のテストに「READ(10)、`blocks = 1`、`expected_len = 2048`、`data_len = 0` が、データ IN として完了する」を含める）。**OUT のデータを受け取るコマンド（WRITE、MODE SELECT）は、データを受け取らず、失敗にする**。
- **`mmc_scsi_read_blocks(ctx, lba, blocks, buf, cap)`**: MSC の転送の大きさごとに呼ぶ（先読みしない）。**`read_sectors` に渡す `epoch` は、コマンドの開始時の値ではなく、エクステントの表が作られたとき（`INDEX`）に記録した、カードの `epoch`**（ISO_MOUNT_DESIGN.md §4.1）。**ゼロ埋め（`size_bytes` 以降）はここで行う**。I/O のエラーは **MEDIUM ERROR（03h/11h/00h）**、`ISO_ERR_EPOCH` も同じ。
- **`mmc_scsi_command_done(ctx)`**: **コマンドの終わり（正常、STALL、リセット、切断のどれでも）に、必ず 1 回呼ぶ**。`execute` が取った、エクステントの表への参照を放す（**参照を放すのは、これだけ**。冪等）。
- **`msc_bot`（C-13、純 C）**: BOT の状態機械（CBW の検証、13 のケース、データ IN / OUT / なし、STALL、CSW、リセット回復）。USB のハードウェアの転送（`xfer`）は、関数ポインタで注入する（手段 1 確定済み）。
- **`msc_bot` のスレッドモデル**: **`msc_bot` の状態は、USB のタスクだけが触る**。`iso_msc_task` は、実行と読み出しだけを担い、完了をキュー（`usbd_defer_func()`）で返す。Reset が実行中に来たら、中止の印を立て、完了を待ってから `command_done`（`ISO_MOUNT_DESIGN.md` §5.1）。
- **`iso_msc_task`（A-14）**: **`mmc_scsi_execute` と `mmc_scsi_read_blocks` は、USB のタスク（`tud_task`。HID も処理する）ではなく、MSC 専用のタスクが呼ぶ**。USB のタスクは、CBW を渡し、ダブルバッファで転送を発行する（ブロックしない）。
- **ブロック長は 2048**。バッファの大きさは、2048 の倍数にする（A-14）。**LUN は 1 つ**。`USB_MSC_ENABLE` が無効なら、記述子に MSC を入れない（今の構成のまま）。**MSC のインターフェース番号は 3**（HID の後）。
- **メディアの状態は `iso_media` が持つ**（`mmc_scsi` から参照する）。Web の `mount` / `eject` は、`iso_media` に対する操作で、次のコマンドの応答と、GET EVENT STATUS NOTIFICATION に反映される。**USB のバスリセット・切断では、グルーが `iso_media_bus_reset()` を呼ぶ**（`prevent_removal` の解除と、進行中のコマンドへの中止の印。**参照は放さない**。`command_done` は、BOT 層が、`iso_msc_task` の完了を待ってから呼ぶ）。**SD の再初期化（抜き取り、I/O エラー）では、SD の監視タスク（ロックを持たない文脈）が `iso_media_force_eject()` を呼ぶ**（`prevent_removal` を無視して `EMPTY` にし、`epoch` を進める）。**`force_eject()` と `bus_reset()` を、`sd_io_lock` を持つ文脈（diskio の中）から呼ばない**。
- INQUIRY の応答の全体（種別 5 のバイトを含む）は、`mmc_scsi` が作る。

### 7.4 HTTP（`iso_api`）
- **実装（C-12a、`components/iso_api/include/iso_api.h`）**: `iso_api_handle(env, rq, rsp)`（PUT 以外の全部。段 3〜13）、`iso_api_headers_check(rq, rsp)`（段 3〜5。本体を読む前）、`iso_api_put_precheck(env, rq, rsp)`（PUT の段 3〜12。真 = 受理、`rsp->put` に id / offset / len）、`iso_api_put_commit(env, put, data, len, rsp)`（本体の受信の後。`iso_op_mutex` を try-lock で取って `iso_upload_write_chunk`）、`iso_api_route` / `iso_api_allow_for_path`（405 の `Allow`）、`iso_api_snapshot_update`（公開ビューのコピー）。`iso_api_env_t` は、`state_lock` / `state_unlock`（`iso_state_mutex`）、`op_trylock` / `op_unlock`（`iso_op_mutex`）、`snapshot`、`media`（`iso_media_t`）、`core`（`iso_core_t`）を持つ。**段 1・2（認証、Origin）は `web_server_iso_guard`（`http_guard_decide`。GET は GET、POST / PUT / DELETE は POST、パスは `HTTP_GUARD_PATH_OTHER`）**。結線は `components/web_server/web_iso.c`（`ISO_ENABLE` のときだけ）。A-13 / A-14 は `web_iso_set_env()`、A-15 は `web_iso_set_put_hooks()`（`recv_chunk` / `release_chunk`）を呼ぶ。テストは `docs/ISO_API_TESTS.md`。
- **`iso_api_put_precheck()` と `iso_api_put_commit()`**: `PUT` の、本体を読む前の判定（`iso_api_put_precheck`。`WEB_API.md` §8 の判定の順序の 3〜12。空き容量のキャッシュ値の 507 を含む）。結果は「受理して本体を読む」か「エラーの応答（ステータスとコード）」。**エラーのときは、グルーは本体を読まずに応答して、`Connection: close` を付ける**（A-15 が最初に、これが実際にソケットを閉じることを確認する）。受理したら、グルーは、**チャンクの全体を、`ISO_PUT_RECV_TIMEOUT_S` 以内にバッファに受信してから**、`iso_api_put_commit()`(中で `iso_upload_write_chunk`)を呼ぶ。**受理の結果（`iso_api_put_t`）は、受理したときのカードの世代（`has_epoch` / `epoch`。`iso_blockdev_t.epoch`）を持ち、`iso_api_put_commit()` は、書く前に現在の世代と比べる。違えば（受信の間に SD が替わった）、書かずに `503 sd_unavailable`**。**グルーの契約**: 受理の結果を、変更せずに `iso_api_put_commit()` に渡す（`rsp->put` を、そのまま渡してもよい）。同じカードでの再開は、従来どおり受理される。
- **ワイルドカードの URI 照合**（`/api/v1/iso/*`）、`max_uri_handlers` の増加、`http_guard` に `PUT` / `DELETE` と `application/octet-stream` を許可すること（既存は `GET` / `POST` と JSON だけ）、ハンドラーのスタックの実測（A-15）。**定義していないメソッドは 405**。

### 7.5 ワーカーとロック（`ISO_MOUNT_DESIGN.md` §4）
- **純 C の部品は、スレッドセーフではない**。**関数ごとに、グルーが取るロックは、`ISO_MOUNT_DESIGN.md` §4.1 の対応表**。**`iso_core.h`（ジョブの型、`iso_job_step`、`iso_upload_tick`、ビュー更新のコールバック、`iso_media_force_eject` / `bus_reset` のプロトタイプ）は、C-10 が出す**。`iso_worker` の実装は、その後（A-13 の後半）。
- **C-10b の成果物（純 C）**: `components/iso_upload/include/iso_upload.h`（`begin`、`iso_upload_write_chunk`、`finish` の受付、`FINISH` / `INDEX` のステップ、結果の列挙 `iso_res_t`）と `components/iso_core/include/iso_core.h`（ジョブの型、`iso_core_submit*`、`iso_core_pick`、`iso_job_step`、`iso_upload_tick`、`iso_core_sd_reinit`（remount コールバックを引数に取る）、`iso_core_boot`、ビューの型とコールバック）。**グルーへの契約（ロックの取り方、ワーカーのループ、SD の再初期化の呼び出し順、ビューのコールバックの規則）は、`iso_core.h` の先頭のコメント**。テストの説明は `docs/ISO_UPLOAD_TESTS.md`、`docs/ISO_CORE_TESTS.md`。`iso_seams.h` には `iso_fs_t.read_at` を足した（位置指定の読み出し。`close` は読み取りのハンドルにも使う）。
- **ロックの階層**: `iso_op_mutex`（変更する操作の全体。I/O を含む）→ `iso_state_mutex`（公開ビュー。短く、I/O なし）。FatFs の volume mutex → `sd_io_lock`（シームの中が取る。呼び出し側は取らない）。**MSC と `GET` は、`iso_state_mutex` だけを取る**。
- **ワーカー**: 1 つのタスク、`ISO_WORKER_QUEUE`（既定 8）の FIFO と、**`INDEX` が必要なイメージの集合**（キューに積まない）。ジョブは `FINISH` / `INDEX` / `DELETE` / `IDLE_CLOSE`（同じイメージには 1 つ。優先順位は `DELETE`（割り込み、中止の印）、`FINISH`、`IDLE_CLOSE`、`INDEX`。あふれたら `ISO_ERR_BUSY` → API は `503 busy`）。**ステップ関数**（純 C。スレッドは作らないが、`FINISH` のステップの `open_for_read` / `read_at` / `close` や、`IDLE_CLOSE` の `sync` / `close` / `meta` の書き込みなどの**同期 I/O でブロックし得る**。1 回のステップに、複数の I/O が入りうる）: `iso_job_step(ctx, job, budget_bytes)` が `CONTINUE` / `DONE` / `ERROR(iso_err_t)` を返す。`budget_bytes` の既定は `ISO_WORKER_BUDGET_KIB`（1024 KiB）。**`budget_bytes` は処理量の目安で、実行時間の上限ではない**。**中止の印は、ステップの先頭で見る**。アイドルのタイムアウトは、ワーカーが 1 秒ごとに `iso_upload_tick(ctx, now_ms)` を呼んで判定し、`IDLE_CLOSE` を投入する。

### 7.6 Antigravity への依頼
- **A-13**（SD）、**A-14**（USB MSC。**手段 1（`usbd_app_driver_get_cb`）確定済み（2026-11-19、`ISO_MOUNT_DESIGN.md` §5.1）**）、**A-15**（HTTP）。範囲と完了条件は `ISO_MOUNT_DESIGN.md` §8、未確認の項目は同 §10 と `HW_VERIFY.md` I 章。**A-13 は、`iso_seams.h` の合意（#135 マージ済み）の後に進める**。
- **共有ファイル**（`main/main.c`、`main/Kconfig.projbuild`、`main/CMakeLists.txt`、`test/host/CMakeLists.txt`）は、自分の接頭辞の差分だけを小さく（§3）。
- 実機の確認（BIOS / UEFI での CD の起動、Windows の ISO）は、オーナーの物理作業を含む。Antigravity がまとめて具体的に依頼する（Issue #71 の運用ルール 1）。
