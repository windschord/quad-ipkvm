# 「PC 操作」バー（`KvmPanel`）のテストの結果

作成: 2026-12-04（Issue #195 の画面の部分）。仕様は `docs/WEB_API.md` 6（`0x83` KVM_STATE）と 7（`/api/v1/kvm/*`、`/api/v1/power/*`）、`docs/INTERFACES.md` 6.7 の 5。ファームウェア側（`kvm_ctrl` の高速な読み出し、`kvm_api_encode_ws_event`、IDF の接着）はこの文書の対象外。

## 1. 変更の要点

- `components/web_server/web/app.js` に、`// ==== KVM panel (begin) ====` から `(end)` までのブロック `KvmPanel` を足した（`IsoViewer` / `PasteViewer` と同じ作り: 純粋な関数と、`deps` を受け取る `create()`）。
- `index.html`: ツールバー（`.bar`）と映像の間に `#kvm-bar`（切替の 1〜4、PWR / HDD の LED、電源・リセット・強制断、インラインの確認、理由・結果の行、「LED の極性は暫定」）。`app.css`: `.kvm-*`（フルスクリーンでは隠す。幅 480px 以下の規則あり）。
- `app.js` の結線: `/ws` の `onopen` / `0x81` DENIED / `onclose` / `disconnectWebSocket` を `kvm.onWsOpen()` / `onWsDenied()` / `onWsClosed()` に渡す。`0x83` は `kvm.onPush(data)`（長さが 12 でないものは無視）。`showView` で `kvm.start()` / `kvm.stop()`。操作の 401 は、ISO と同じ（止めて、1 秒後に `fetchStatus`）。**既存の `0x80`〜`0x82` の枝、`window` / `document` の既存のリスナーは変えていない**（`visibilitychange` を足さず、`document.hidden` を 50 ms の周期の中で見る）。
- データの取り方: 主は `0x83`。`/ws` が開いていて 3 秒以内に有効な `0x83` が来ている間だけ push。それ以外（`DENIED`、切断、3 秒の無音、開く前）は、`GET /api/v1/kvm/status` を 500 ms ごと（`503 not_ready` とタブが隠れているときは 2 秒）。`0x83` が戻れば止まる（飛んでいる応答は捨てる）。

## 2. 判断した点

1. **操作の可否は、サーバーの順序（WEB_API 7）に合わせた**: 未接続 > フォールト > 不明 > 切替中 > 追従中 > ATX 実行中 > 操作の実行中（`last_op_result = pending`）> 反映待ち > ATX ロック > クールダウン。切替ボタンは、ATX ロックとクールダウンを見ない（サーバーも見ない）。
2. **反映待ち**: 202 の後、返った `op_id` が状態に現れるまで（最長 3 秒）、すべての操作を無効にする（202 と次の状態の間に、ボタンが一瞬戻って、二重に押せるのを防ぐ）。
3. **結果の追跡は `op_id` と `kind` の両方が一致したものだけ**を自分の操作とする。実行中を見た後に別の `op_id` になれば「結果は不明」。一度も見えないまま 3 秒で「確認できませんでした」。
4. **強制断は、長押し（1.5 秒、進み具合つき）か、2 段階の確認。** ポインタ（マウス、タッチ、ペン）は長押し。キーボード・支援技術の `click`（`detail === 0`）は、2 段階のインラインの確認にする（長押しはキーボードでできないため）。マウスの短いクリックは、案内の文だけ。長押しの途中で、離す / `pointercancel` / `blur` / 表示中の PC が変わる / 操作できなくなる / タブが隠れる、のどれかが起きれば取り消す（送らない）。
5. **確認の間に表示中の PC が変われば、送らずに取り消す**（確認した `PC N` と、押した瞬間の `active_channel` が違うとき）。確認は 8 秒で時間切れ。送るチャンネルは、`yes` / 長押し完了の瞬間の `active_channel`。
6. **時計は `Date.now()` の差を足すだけ（巻き戻しは 0、1 回の進みは 1 秒まで）**にした。時刻の補正やスリープで、長押しの 1.5 秒や確認の時間が、一気に進まないようにするため。`performance.now()` は、既存の H.264 のテストが差し替えるので使わない。
7. **キーボードの入力との関係は、既存の ISO・貼り付けのボタンと同じ**: 入力が有効な間は、`window` の `keydown` がキーをターゲットへ送って `preventDefault` するので、バーのボタンはマウスで押す（既存の案内の文のとおり）。確認を出したとき、入力が有効でなければ「やめる」にフォーカスを移す（有効なら移さない）。バー内の `Escape` は、確認・長押しの取り消し。
8. **`0x83` の `pc_led_valid` は、チャンネルが確定していないとき（`state` が unknown、または `active_channel` が 0）は 0 として扱う**（契約は unknown のとき 0 と言っているが、unknown 以外で 0 のときの規定はない。どの PC の LED か決まらないので）。
9. 状態 API の JSON は、型が合わないものを丸ごと捨てる（`null` を返して、ポーリングの失敗として扱う）。認証の状態の応答など、別の形の JSON が来ても、表示は変わらない。

## 3. テスト（`node tools/test/check_kvm_panel.js`。`ctest` の `check_kvm_panel`）

依存なし。`app.js` から `KvmPanel` のブロックを取り出して動かす。

| 区分 | 内容 |
|---|---|
| (A) 純粋な関数（38166 件） | **(a) `0x83` のデコード**: 固定のベクトル、`flags` 256 通り × `state` 5 × チャンネル 5 を、別に書いた期待値と比較、`cooldown` / `op_id` の各バイト（`0xFFFFFFFF` の符号を含む）、範囲外（`state` 5 以上、チャンネル 5 以上、`kind` 5 以上、`result` 4 以上）、型の違い、長さ 0〜20（12 以外は無視）、予約ビット、LED が無効なときの `pwr` / `hdd`、チャンネル未確定のときの LED。**(b) 状態 API の JSON**: `pc_led` が `null` / 欠落 / 配列でない、`active_channel` が `null` / 欠落、`age_ms` の境界（500 は有効、501 は無効、負、`null`、小数、文字列）、要素の選び方（`channel` の値。順序ではない）、`pwr` / `hdd` が `null`、不正な型・範囲（30 種類）、`last_op` の全 kind × result、`cooldown_ms` の 65535 での頭打ち、認証の状態の JSON の拒否、0x83 と同じ内容なら同じ形になること。**(c) HDD の保持**: 149 / 150 ms の境界、時計が戻った場合、チャンネルの変更・LED 不明での破棄、10 ms 点灯 / 30 ms 消灯の速い点滅が点灯のままに見えること。**(d) 無効の条件と理由**: 12 の条件の全組み合わせ（約 7680 通り）を、別に書いた優先順の表と比較、文言、クールダウンの秒（切り上げ）。**(e) エラー**: WEB_API 7 の全エラー（400、409 の 4 種、429 + `Retry-After`、503 の 2 種、500）と 401 / 403 / 通信失敗 / その他、`Retry-After` の変な値、文言がすべて違うこと。**(f) 状態機械**: 切替、確認（はい / やめる / 時間切れの 7999 / 8000 ms、表示中の PC の変更、無効になった）、長押し（1499 / 1500 ms、離す、PC の変更、無効になった）、送信中の二重送信、取り消しの優先順位、乱数 24000 手の不変条件（送るのは、決めた条件のときだけ、送信中に二度送らない、`done` なしで送信中を出ない）。**(g) 取り方の切り替え**: 3 秒の境界（2999 / 3000）、開く前・切断・DENIED、ポーリングの間隔と、動く条件。**(h) 結果の追跡**: 一致 / 不一致（`op_id`、`kind`）、実行中を見た後の置き換え、3 秒の境界、`op_id` が `0xFFFFFFFF`。時計。画面の内容 `buildView`（LED の文字と記号、無効、確認、長押しの進み具合） |
| (B) `create()`（偽の DOM / `fetch` / タイマー） | 0x83 での表示の更新（LED の 点灯 / 消灯 / 不明（`—`）、チャンネルの強調と `aria-current`、無効の理由）、不正なフレームの無視、HDD の保持（時刻を進めて 149 / 150 ms）、ポーリング（50 ms 後に最初、500 ms ごと、隠れたタブ、503 not_ready、失敗の各種からの回復、401、飛んでいる応答の破棄、1 つずつ）、**3 秒でポーリングに切り替わる / `0x83` で止まる / 切断 / DENIED**、`AbortController` による 2 秒 / 10 秒の打ち切り、電源・リセット（確認 → 送信。リクエストの URL・メソッド・本文・`credentials`・`Content-Type`）、**押した時点のチャンネル**（確認の間に PC が変わると送らない）、強制断（長押し 1499 / 1500 ms、離す 4 種類、右ボタン、PC の変更、無効になる、タブが隠れる、キーボードの 2 段階、マウスの短いクリック、`contextmenu`）、確認の取り消し（8 秒、Escape）、**二重送信（送信中は 1 回だけ）**、切替、エラー表示（上の全エラーを、電源と切替の両方で）、結果の追跡（完了 / 中断 / 置き換え / 3 秒で確認できず / 返事より先に状態が来る / `op_id` なし）、停止と再開、表示を書き換えるのは変化したときだけ、DOM の違反（`style`、`innerHTML`）がないこと |
| (C) `app.js` 全体 | `0x83` が結線されている、**既存の `0x80`〜`0x82` が変わらない**（文言、`USB` の表示、キーの送信、切断と 1 秒の再接続、DENIED の 2 種類と再接続しないこと）、長さが違う `0x83` の無視、DENIED / 切断でポーリング、`503 not_ready`、401 とログアウトで停止・再ログインで再開、操作の要求がアプリの中で正しく出ること、入力が有効なときにフォーカスを動かさないこと、`AbortController` の受け渡し |
| (D) 静的な検査 | `index.html` の id・`type="button"`・初期の `disabled` / 隠し、`aria-label`、`role`、バーの位置、インラインのスタイル・ハンドラが無いこと、`app.css` の規則（隠す、フルスクリーン、幅、タッチの大きさ）、`KvmPanel` が `innerHTML` / `eval` / ログ / ダイアログ / ストレージ / URL の直書きを使わないこと、`fetch` の呼び方と 2 つの要求の `credentials`、結線の正規表現、新しい `window` / `document` のリスナーを足していないこと |

資産の C のテスト（`test/host/web_assets/test_web_pages.c`: インラインのスクリプト・スタイル・`on*`、`innerHTML`、`fetch` の呼び方、外部の URL など）は、変更せずに通る。ホストテスト全体: **132 個すべて成功**（`check_kvm_panel` を含む。変更前は 131）。

## 4. ミューテーションテスト（`node tools/test/check_kvm_panel.js --mutations`）

変異体は `tools/test/kvm_panel_mutants.js`（`from` を `to` に 1 か所だけ置き換える。`from` は `app.js` にちょうど 1 回現れる）。**全件実行**し、1 つでも落ちれば「殺した」。`--only=ID,ID` で一部だけ実行できる。結果の JSON は作らない。

**合計 591 個 / 殺した 570 / 同値 21 / 生き残り 0**（一致しなかったもの 0）。

| 区分 | 対象 | 個数 | 殺した | 同値 |
|---|---|---|---|---|
| K | 定数・表（時間の境界、URL、番号の表） | 45 | 44 | 1 |
| C | 時計 `makeClock` | 5 | 5 | 0 |
| D | `0x83` のデコード `decodeKvmState` | 45 | 45 | 0 |
| J | 状態 API の JSON の変換 `modelFromStatus` | 59 | 52 | 7 |
| H | HDD の 150 ms の保持 | 10 | 10 | 0 |
| L | データの取り方（3 秒、ポーリングの間隔） | 14 | 14 | 0 |
| B | 無効の条件と理由の優先順位 `blockReason` | 24 | 23 | 1 |
| T | エラー・確認・取り消しの文言 | 52 | 50 | 2 |
| F | 操作の状態機械 `flowStep` | 51 | 49 | 2 |
| R | 結果の追跡 `trackStep` | 19 | 19 | 0 |
| V | 画面の内容 `buildView` | 49 | 49 | 0 |
| U | 画面への反映（DOM） | 41 | 38 | 3 |
| A | 状態の反映と `/ws` のイベント | 17 | 17 | 0 |
| P | ポーリング | 19 | 19 | 0 |
| S | 操作の送信 | 38 | 36 | 2 |
| E | 操作の入口（確認、二重送信、チャンネル） | 23 | 22 | 1 |
| W | イベントの結線（長押し、確認、Escape） | 29 | 29 | 0 |
| I | 周期の処理、開始・停止 | 37 | 35 | 2 |
| X | `app.js` の結線（`/ws`、401、時計） | 14 | 14 | 0 |

### 4.1 同値の変異体（理由）

| ID | 変異 | 理由 |
|---|---|---|
| K046 | isChannel: typeof check removed | isChannel の typeof n === number を外しても、Number.isInteger は数値以外に false を返すので、結果は同じ（防御の二重化） |
| J02 | status: array check | JSON の配列には state が無いので、直後の state の検査が必ず null を返す（Array.isArray は防御の二重化） |
| J03 | status: state type check | indexOf は厳密な等価で比べるので、文字列でない値は必ず -1（typeof の検査は防御の二重化） |
| J15 | status: last_op type | last_op が数値・文字列など、オブジェクトでないとき、lo.op_id は undefined で、直後の Number.isInteger が null を返す |
| J16 | status: last_op array | last_op が配列のとき、lo.op_id は undefined で、直後の Number.isInteger が null を返す |
| J21 | status: kind type | indexOf は厳密な等価で比べるので、文字列でない kind は必ず -1（typeof の検査は防御の二重化） |
| J22 | status: result type | indexOf は厳密な等価で比べるので、文字列でない result は必ず -1（typeof の検査は防御の二重化） |
| J33 | status: element type check | オブジェクトでない要素（数値、文字列、真偽値）の .channel は undefined で、e.channel === ch が必ず偽（typeof の検査は防御の二重化） |
| B22 | block: tracking before switching | state は 1 つの値なので、switching と tracking の検査の順序は、結果に影響しない |
| T27 | error: cooldown retry positive | 直後の n > 0 の検査が、0 以下の値を同じ「秒数なし」の文にする（retryAfterSec > 0 は防御の二重化） |
| T39 | error: code type | error が文字列でないとき、code は数値などになり、どの比較にも一致しないので、文字列のときの空の code と同じ文になる |
| F27 | flow yes: sends the stored channel | yes では、stale() が ev.channel === flow.channel を確かめた後なので、ev.channel と flow.channel は同じ値 |
| F44 | flow tick hold: sends the stored channel | tick の長押しでは、stale() が ev.channel === flow.channel を確かめた後なので、ev.channel と flow.channel は同じ値 |
| U24 | ui: press and reset swapped | 電源とリセットの無効の条件は、同じ式（rAtx !== null \|\| !idle）なので、入れ替えても同じ |
| U39 | note: empty text | setNote の呼び出しは、すべて空でない文を渡す（text の検査は防御）。空の note は、空の文として表示されるだけで、見た目は null と同じ |
| U40 | note: default kind | setNote の呼び出しは、すべて kind を渡す（既定値は防御） |
| S13 | send: retry-after positive | apiErrorText が、retryAfterSec > 0 でない値を、秒数なしの文にする（二重の検査） |
| S14 | send: retry-after finite | apiErrorText が、isFinite でない値を、秒数なしの文にする（二重の検査） |
| E06 | entry: not running | stop() が model を null にするので、止まった後の操作は blocked になり、flowStep は何もしない（running の検査は防御の二重化） |
| I01 | tick: not running | stop() が setInterval を止めるので、止まった後に tick は呼ばれない（running の検査は防御の二重化） |
| I29 | stop: timer forgotten | S.timer = null を外しても、2 回目の clearInterval は無害で、start() が S.timer を上書きする |

実行の途中で見つかった穴を、次のテストで塞いだ（変異体が最初に生き残った例）: `last_op` の `kind` が `power_force` のときの追跡、`active_channel` の欠落、チャンネルが `null` のときの LED の要素、`pc_led` がオブジェクトのとき、同じチャンネルの要素が 2 つあるとき、不正な `0x83` が「生きている印」にならないこと、止めている間の `0x83`、チャンネルが変わったときの強調の移動、通知の文が見えること、受理した時刻から数えること、電源の操作が 200 で返ったとき、反映待ち / 状態を取得できない間は操作を始めないこと、古い通知が新しい送信で消えること、リセットと強制断の確認のフォーカス、確認の最中のマウスのクリックの案内、隠れたタブでの確認と長押し、飛んでいる古いポーリングが再開後の印を消さないこと、状態 API が 200 だけを受け入れること、401 の扱い、`app.js` が `AbortController` を渡すこと。

## 5. 実ブラウザでの確認（コミットしない。モックのサーバーと Playwright）

実機と同じ CSP（`default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self' ...`）を付けた、自己署名の HTTPS のモックのサーバー（`/ws` に `0x80` と `0x83`、`/api/v1/kvm/status`、POST を WEB_API 6・7 のとおりに返す）に、Chromium（Playwright）でつないで、次を確認した（42 項目すべて合格。CSP 違反とページのエラーなし）:

1. `0x83` で LED が変わる（点灯 / 消灯 / 不明の `—`）、HDD の点灯が 150 ms 保持される、リアルタイムの表示。
2. 電源: 確認 → 送信（`{"channel":2}`、`application/json`）→ ATX 実行中 → 完了 → クールダウン 3 秒 → 戻る。やめるでは送らない。
3. 強制断: 700 ms で離すと送らない（進み具合のバーが出る）、1.4 秒では送らず 1.5 秒で `/api/v1/power/force`、キーボード（Enter）は 2 段階の確認、Escape で取り消し。タッチ（CDP）の長押しも同様。
4. 切替: 切替中の表示、PC 3 に切り替わる、現在のチャンネルは押せない。
5. `0x83` を止める → 3 秒で「定期取得」に切り替わる、`/ws` を切る → 約 500 ms ごとにポーリング、`0x83` が戻ると止まる。
6. 未接続（`ready = 0`）、フォールト。確認の間に PC が変わると、送らずに取り消す。
7. 幅 360px と 320px で、横スクロールなし、バーの外に出ない、ボタンは 32px 以上。
8. DENIED（操作者でない）で、ポーリングで動く。

## 6. 未確認

- 実機のファームウェア（`0x83` の送信、`kvm_ctrl` の高速な読み出し）は未実装 / 別作業のため、実機での遅延（目標 100 ms 未満）は未測定（INTERFACES 6.7 の 6）。
- Firefox / Safari、および iOS / Android の実機のタッチでの長押し（`pointer capture`、長押しのメニュー）は未確認。Chromium のタッチのエミュレーションだけ。
- LED の極性は暫定（`HW_VERIFY.md` C4 まで）。画面に常に出している。
