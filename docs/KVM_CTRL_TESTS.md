# kvm_ctrl のテストとミューテーションテストの結果

作成: 2026-11-10、更新: 2026-11-10(クールダウンの起点を ATX 操作の終了に変更)、2026-11-29(KVM のボタンを `KVM_BOARD_LINE_KVM_1..4` に、PC の LED の読み出し `kvm_ctrl_read_pc_led` を追加。`docs/INTERFACES.md` 6.6 の段階 1、Issue #180)、2026-12-04(表示中の PC の LED の高速読み出し `pc_led_active_poll_ms`。`INTERFACES.md` 6.7、Issue #195)(Issue #85、C-5a)。`components/kvm_ctrl`(`kvm_logic` と HAL の結線)とモック HAL(`test/host/kvm_board/`)のホスト単体テストの構成と、`kvm_ctrl.c` に対するミューテーションテストの結果。シナリオとテストの対応は `docs/KVM_LOGIC_SCENARIOS.md` の 5 章。

## 1. テストの構成

| ファイル | 内容 | 件数(Unity のテストケース) |
|---|---|---|
| `test/host/kvm_board/test_kvm_board_mock.c` | モック HAL 自身(ボード側の義務の再現、失敗の注入、違反フラグ、記録、`KVM_1..4`、`read_pc_led`、同じアドレスの読み出しと旧ドライバの模擬) | 43 |
| `test/host/kvm_ctrl/test_kvm_ctrl_init.c` | 初期化の手順、設定・HAL の検証、LED の変換、起動直後の状態 | 21 |
| `test/host/kvm_ctrl/test_kvm_ctrl_ops.c` | 切替・ATX の出力と順序(切替のボタン = 押す先の `KVM_n`)、判定の順序、クールダウン、操作の記録、状態の報告 | 49 |
| `test/host/kvm_ctrl/test_kvm_ctrl_fault.c` | HAL の失敗・時刻の巻き戻り・`kvm_logic` の出力の不整合 -> フォールトのラッチ | 27 |
| `test/host/kvm_ctrl/test_kvm_ctrl_pcled.c` | `kvm_ctrl_read_pc_led`(引数、未対応、フォールト、IDLE でない間の BUSY、成功、HAL の BUSY / -1 / `ERR_ADDR`、A0/A1 と `board_addr` が変わらないこと) | 19 |
| `test/host/kvm_ctrl/test_kvm_ctrl_pcpoll.c` | PC の LED の周期読み出し（`pc_led_poll_ms`。無効、巡回の順序、間隔、値と経過時間、ATX・切替の間は HAL を呼ばないこと、BUSY・読み出し失敗・`ERR_ADDR`・フォールト） | 13 |
| `test/host/kvm_ctrl/test_kvm_ctrl_pcactive.c` | 表示中の PC の LED の高速読み出し（`pc_led_active_poll_ms`。`INTERFACES.md` 6.7。無効、間隔と `now_ms`、`board_addr` のチャンネルだけ、ATX のパルス中・切替中・どの `kvm_logic` の状態でも読むこと、旧ドライバ（BUSY）、読み出し失敗・BUSY・`ERR_ADDR`・フォールト、周期読み出しの飛ばし、ATX の出力が高速読み出しに依らないこと） | 33 |
| `test/host/kvm_ctrl/test_kvm_ctrl_fuzz.c` | 不変条件を全 tick で検査するファズ(固定シード、ASan/UBSan) | 3 |
| `test/host/kvm_ctrl/kc_common.h` | テスト共通の部品(フィクスチャ、HAL の呼び出しの文字列化) | - |

合計 208 件(`test/host/CMakeLists.txt` の既存の自動発見で、ctest の実行ファイルは 8 つ増える。#195 の前は 169 件・7 つ、段階 1 の前は 117 件・5 つ)。

**ファズの検査**(全 tick の後): (1) モックの違反フラグ(全線 High でない `set_addr`、同時に 2 本の `assert_line`、範囲外の引数)が立たない (2) 同時に有効な線は 1 本以下 (3) フォールト後は `assert_line` / `set_addr` / `release_line` が 0 回、`release_all` が tick ごとに 1 回、線はラッチの次の tick までに全部下がる (4) すべての `assert_line` の `max_ms` は種別の上限以下(ATX は `KVM_ATX_HARD_MAX_*`) (5) 線が有効なのは、対応する `kvm_logic` の状態(KVM: `SWITCH_PULSE`、ATX: `ATX_PULSE` かつ LED == 現在チャンネル)のときだけ (6) フォールトでなければ、ボードの A0/A1 が `kvm_logic` の出力と一致する (7) 要求の結果が、状態から決まる期待値(WEB_API.md 7 章の判定順序を独立に実装した oracle)と一致し、受理のときだけ `op_id` が 1 進み、要求は HAL を呼ばない (8) 実行中の操作は、対応する状態にいる間だけで、フォールトなら残らない。(9) KVM のボタンは、押す先のチャンネル(`kvm_logic` の出力の `a0a1_channel`)の `KVM_BOARD_LINE_KVM_1..4` だけが有効で、他の `KVM_n` と非推奨の `KVM_BOARD_LINE_KVM` は有効にならない(A0/A1 とも一致)。(10) `read_pc_led`(全 tick の間にランダムに呼ぶ。`INTERFACES.md` 6.6。現在のアドレスと同じチャンネルは A0/A1 に触れない 6.7): (a) `kvm_logic` が `IDLE` でない、線が有効、pending の操作がある、フォールト中のときは、HAL の `read_pc_led` が呼ばれない (b) モックの違反フラグ(線が有効なときの `read_pc_led`、範囲外の引数)が立たない (c) HAL を呼んだら、A0/A1 は元に戻る(`KVM_BOARD_ERR_ADDR` の注入のときだけ戻らずフォールトになる)。`board_addr` は変わらない (d) 結果が、状態と HAL の戻り値から決まる期待値(OK / BUSY / READ_FAILED / FAULT)と一致し、フォールトになるのは `ERR_ADDR` のときだけ。(11) 表示中の PC の LED の高速読み出し(`INTERFACES.md` 6.7。`pc_led_active_poll_ms` を seed ごとに 0 / 10 / 20 / 50 / 130 から、`pc_led_poll_ms` を 0 / 100 / 300 から振り、4 seed に 1 つで旧ドライバ（同じチャンネルでも線が有効なら BUSY）を模擬する): 独立なモデル(最後に読めた tick の時刻。フォールトでなければ、間隔が来た tick に 1 回、`board_addr` のチャンネルを読む。旧ドライバで線が有効なら BUSY で、間隔を進めない)と、tick ごとの `read_pc_led` の呼び出しの回数・戻り値が一致する。フォールトで終わった tick には呼ばない。線が有効なときも読み、違反フラグは立たない。(12) ATX の安全: 同じ seed・同じ乱数列で、`pc_led_active_poll_ms`(0 / 50 / 10 / 130 / 1)と旧ドライバの有無だけを変えても、`set_addr` / `assert_line` / `release_line` / `release_all` の呼び出しの列(順序・引数・`max_ms`・戻り値・時刻)、tick の戻り値、`kvm_logic` の状態、フォールト、操作の結果が変わらない(tick ごとのハッシュの比較。HAL が正常な 30 seed と、失敗を注入する 30 seed、各 12000 tick。`test_fuzz_atx_outputs_do_not_depend_on_the_fast_read`)。

モックの呼び出しの記録(`MOCK_LOG_MAX` = 4096 件)は、ファズが **tick ごとに空にする**(`calls[]` の累積カウンターは残す)。空にしないと、記録が(1 tick に 2 件以上、4096 件なので)2000 tick 余りで満杯になり、以降の tick で (4) の検査とパルスの集計が何も見なくなる(PR #102 の指摘。修正前は、KVM パルスの集計が 1881 回、ATX パルスが 1361 回にとどまっていた)。1 tick の中で記録が溢れたら、ファズが失敗する。

空振りでないことの確認(件数の下限)も入れている。実測(固定シードなので毎回同じ。段階 1 で `read_pc_led` の呼び出しをファズに混ぜたので、乱数の列が変わり、以前の値とは違う): HAL が正常な 150 シード x 20000 tick で、切替の受理 18337 件、電源操作の受理 13225 件、KVM パルス 18210 回、ATX パルス 12943 回、操作の完了 21153 件・中断 10319 件、フォールト 0 回、`read_pc_led` の呼び出し 449672 回(引数が不正 24101、`IDLE` でない・線が有効などで HAL を呼ばずに BUSY 368710、OK 39814、HAL の BUSY 5731、READ_FAILED 11316)。HAL の失敗を注入する 150 シード x 20000 tick で、フォールト 1530 回(`set_addr` 155、`assert_line` 166、`release_line` 161、`read_led` 384、`read_pc_led` の `ERR_ADDR` 664)と、フォールトからの再起動 1527 回(KVM パルス 17261 回、ATX パルス 12916 回)、`read_pc_led` の呼び出し 450392 回。

#195 で、高速読み出しと旧ドライバの模擬をファズに混ぜた(乱数の列が変わったので、上の値は #195 の後の実測。`ST` の `切替の受理 18374、電源操作の受理 13220、KVM パルス 18248、ATX パルス 12937、完了 21184、中断 10320`)。HAL が正常な 150 シードのうち、高速読み出しが有効な seed は 116 で、高速読み出しの呼び出し 1127790 回(うち、線が有効な tick での読み出し 269710 回、旧ドライバの BUSY 118467 回)。

### 1.1 段階 1(Issue #180、`INTERFACES.md` 6.6)で足したテスト

| ファイル | テスト | 固定すること |
|---|---|---|
| `test_kvm_ctrl_ops.c` | `test_select_presses_only_the_target_channel_button` | 全 12 通り(元のチャンネル x 目標)で、パルスの間に有効なのは目標の `KVM_n` だけ(他の `KVM_n`、ATX の線、非推奨の `KVM_BOARD_LINE_KVM` は無効)。A0/A1 も目標。`assert_line` は 1 回で `max_ms` = パルス + 余裕、`release_line` も同じ線 |
| `test_kvm_ctrl_ops.c` | `test_select_timeout_revert_presses_no_extra_button` | LED が追従せず A0/A1 を戻すとき、押したボタンは目標の 1 本だけ(戻しでは何も押さない) |
| `test_kvm_ctrl_ops.c` | `test_kvm_button_follows_a0a1_channel_not_the_op_channel` | 押すボタンは、`kvm_logic` の出力の `a0a1_channel` で決まり、`last_op.channel` ではない(`kvm_logic` の目標を受理後に書き換えて、戻しの切替のように目標と違うチャンネルのボタンを押す出力を作る) |
| `test_kvm_ctrl_ops.c` | `test_kvm_button_is_never_pressed_in_the_tick_that_changes_a0a1` | A0/A1 を変える tick にボタンは押されない(次の tick) |
| `test_kvm_ctrl_fault.c` | `test_kvm_button_line_matches_a0a1_channel_and_needs_pending_select` | 全チャンネル x pending なし / 切替 / 押下 / リセット / 強制断で、`e_kvm_low` は pending の切替があるときだけ `a0a1_channel` の `KVM_n`。それ以外は不整合のフォールト |
| `test_kvm_ctrl_fault.c` | `test_pending_select_does_not_justify_an_atx_line` | pending の切替で、`e_power_low` / `e_reset_low` の線は有効にならない(不整合のフォールト) |
| `test_kvm_ctrl_fault.c` | `test_fault_when_kvm_button_moves_to_another_channel_while_pressed` | 押している間に押す先が別のチャンネルに変わる出力は、押していた線を先に離して(`r4@90 R@90`)フォールト。`set_addr` も新しい `assert_line` もしない |
| `test_kvm_ctrl_pcled.c` | 19 件(上の表) | 引数・未初期化・未対応・フォールト中の判定の順序、成功で値と A0/A1 の復帰(`board_addr` 不変、`set_addr` を呼ばない)、全 10 の `kvm_logic` の状態で `IDLE` でなければ BUSY(HAL を呼ばない。pending の操作や有効な線に頼らずに状態だけでも)、有効な線・pending の操作があれば `IDLE` でも BUSY(防御)、HAL の BUSY は BUSY でフォールトなし、-1 などは READ_FAILED でフォールトなし、`ERR_ADDR` は `release_all` + フォールト(`KVM_CTRL_FAULT_PC_LED_ADDR`)でその後の要求は `hw_fault` |
| `test_kvm_ctrl_fuzz.c` | 不変条件 (9)(10) | 上の説明 |
| `test_kvm_board_mock.c` | 13 件 | `KVM_1..4` の連続性・上限・同時 1 本・自動解除、`read_pc_led` の値・BUSY(A0/A1 に触れない)・復帰・違反フラグ・戻り値の注入(`ERR_ADDR` だけ戻さない)・`mock_init` での初期化 |
| `test_kvm_board_logic.c` | `test_fuzz_state_machine_invariants`(期待値の最小修正) | `KVM_BOARD_LINE_COUNT` が増え、ドライバがまだ `KVM_1..4` を知らない(`line_to_gpio` が -1 を返し、`begin_assert` が失敗する。安全側で意図どおり)ので、「`line < COUNT` ならアサートできる」という期待値を、`driver_knows_line()`(POWER / POWER_FORCE / RESET / 旧 KVM)に直した。ドライバのコードは変えていない。段階 2 で `KVM_1..4` に対応したら戻す |

### 1.2 PC の LED の周期読み出し（2026-11-30、Issue #180、`WEB_API.md` 7.1 の `pc_led`）

`kvm_ctrl_config_t.pc_led_poll_ms`（0 = 読まない。既定 0）ごとに、`kvm_ctrl_tick` の末尾で、チャンネル 1→2→3→4 の順に 1 チャンネルずつ `kvm_ctrl_read_pc_led` で読む。読めた値は `kvm_ctrl_get_status` の `pc_led[]`（`valid` / `pwr` / `hdd` / `age_ms`）に出る。

| ファイル | テスト | 固定すること |
|---|---|---|
| `test_kvm_ctrl_pcpoll.c` | `test_disabled_by_default`、`test_disabled_when_hal_has_no_read_pc_led` | 既定は読まない（HAL を呼ばない、`pc_led_enabled` が false）。HAL が NULL でも読まない |
| `test_kvm_ctrl_pcpoll.c` | `test_round_robin_one_channel_per_interval`、`test_not_read_before_interval_elapsed` | 連続する読み出しはチャンネルが 1 つずつ進む（1→2→3→4→1）。間隔の手前では読まず、ちょうど間隔で読む。ATX と KVM の線は動かさず、A0/A1 は元に戻る |
| `test_kvm_ctrl_pcpoll.c` | `test_values_and_age_in_status`、`test_age_is_per_channel`、`test_age_saturates_at_uint32_max` | pwr / hdd の値がチャンネルごとに正しい。経過時間はチャンネルごとに「そのチャンネルを読んだ時刻」から数える（連続 4 回の直後は 300 / 200 / 100 / 0 ms）。`UINT32_MAX` で頭打ち |
| `test_kvm_ctrl_pcpoll.c` | `test_busy_during_atx_pulse_does_not_call_hal_and_resumes`、`test_busy_during_switch_does_not_call_hal` | ATX・切替の最中は HAL の `read_pc_led` を呼ばない（A0/A1 が ATX と共通のため）。終わった tick で読むなら、線を解除した後。終わったら再開する |
| `test_kvm_ctrl_pcpoll.c` | `test_board_busy_retries_next_tick_without_advancing` | ボードが BUSY なら、毎 tick 再試行し、順序を進めない。解ければそのチャンネルから読む |
| `test_kvm_ctrl_pcpoll.c` | `test_read_failure_invalidates_channel_and_advances` | 読めなかったチャンネルだけ無効（`valid` = false）にして、次のチャンネルへ進む。フォールトにしない |
| `test_kvm_ctrl_pcpoll.c` | `test_addr_restore_failure_latches_fault`、`test_poll_stops_after_other_fault` | `ERR_ADDR` を返した tick が `ERR_FAULT` を返してラッチする。フォールト後は読まない |

### 1.3 表示中の PC の LED の高速読み出し（2026-12-04、Issue #195、`INTERFACES.md` 6.7）

`kvm_ctrl_config_t.pc_led_active_poll_ms`（0 = 無効。既定 0。Kconfig `KVM_PC_LED_ACTIVE_POLL_MS`、既定 50）ごとに、`kvm_ctrl_tick` が、ボードの A0/A1（`board_addr`）のチャンネルを、HAL の `read_pc_led` で**直接**読む。`kvm_logic` の状態・pending の操作・有効な線に関係なく（A0/A1 を変えないので）、出力の適用（`apply_outputs`）の**後**、フォールトでない tick だけ。周期読み出し（`pc_led_poll_ms`）は、`board_addr` のチャンネルの番を飛ばす。ATX の出力と A0/A1 の適用順は変えない。

**モック（`test/host/kvm_board/`）**: `read_pc_led` は、channel が直前に `set_addr` で設定したアドレス（`addr`）と同じなら、A0/A1 に触れず（`addr_changes` を増やさず）、**線が有効でも BUSY を返さず**（違反フラグも立てず）読む。それ以外のチャンネルは、6.6 のとおり（線が有効なら BUSY と違反フラグ、無ければ変えて戻す）。`mock_set_legacy_busy_on_same_channel(m, true)` は、旧ドライバの模擬（同じアドレスでも線が有効なら BUSY。違反フラグは立てない。既定 false。`mock_init` で消える）。

| ファイル | テスト | 固定すること |
|---|---|---|
| `test_kvm_board_mock.c` | `test_read_pc_led_same_channel_does_not_touch_addr`、`..._is_read_while_any_line_is_active`、`..._return_value_injection_never_touches_addr`、`..._keeps_the_addr_set_by_set_addr_even_after_err_addr` | 同じアドレスは A0/A1 に触れない（`addr_changes` 不変）。全 `KVM_BOARD_LINE_COUNT` 本の線のどれが有効でも読め、BUSY でも違反でもない（別のチャンネルは BUSY と違反フラグのまま）。戻り値の注入・`fail_nth` は同じアドレスでも効くが、アドレスは動かない。`ERR_ADDR` で戻せなかった後は、そのチャンネルが「同じアドレス」 |
| `test_kvm_board_mock.c` | `test_legacy_busy_on_same_channel_returns_busy_while_a_line_is_active`、`test_init_clears_read_pc_led_state`（更新） | 旧ドライバの模擬: 線が無ければ読め、線が有効なら BUSY（値を書かない、A0/A1 に触れない、違反フラグなし）。別のチャンネルは違反。`mock_init` で消える |
| `test_kvm_board_mock.c`、`test_kvm_ctrl_pcled.c` | `test_read_pc_led_returns_values_and_restores_addr`、`test_success_returns_values_and_restores_addr`（期待値の更新） | 現在のアドレスと同じチャンネルは、`addr_changes` が増えない（それ以外は +2） |
| `test_kvm_ctrl_pcactive.c` | `test_default_config_has_no_active_poll`、`test_disabled_reads_nothing_when_both_intervals_are_zero`、`test_zero_active_interval_keeps_the_periodic_read_of_every_channel_including_board_addr`、`test_pc_led_enabled_follows_either_interval_and_the_hal` | (f) 既定は 0。両方 0 なら読まず `pc_led_enabled` は false。高速が 0 なら、周期読み出しは `board_addr` のチャンネルも読む（従来どおり）。`pc_led_enabled` は、HAL があり、どちらかの間隔が 1 以上のとき true（HAL が NULL なら、どちらがあっても false で HAL を呼ばない） |
| `test_kvm_ctrl_pcactive.c` | `test_reads_only_the_board_addr_channel_at_the_interval`、`test_reads_each_displayed_channel_1_to_4`、`test_first_read_is_at_the_first_tick_then_one_interval_later`、`test_interval_is_counted_from_now_ms_not_from_the_tick_count`、`test_interval_of_one_reads_on_every_tick_and_a_long_interval_rarely`、`test_status_value_and_age_follow_the_reads` | (a) `board_addr` のチャンネル（1..4 のすべて）だけを、ちょうど間隔ごと（10 ms 刻みで 50 ms なら 10 回/500 ms）に読む。最初の tick で読み（`board_addr` は init で 1）、間隔の手前では読まない。20 ms 刻みの tick では 60 ms ごと（経過 >= 間隔）。A0/A1 に触れず、ATX・KVM の線も動かさない。表示中でないチャンネルは更新しない。値と `age_ms`（読んだ tick で 0、10 ms ずつ増え、間隔内で読み直す） (i) |
| `test_kvm_ctrl_pcactive.c` | `test_reads_while_an_atx_pulse_is_active`、`test_reads_while_each_atx_action_pulses` | (b) 強制断・電源・リセットのパルス中（線が有効）も毎間隔読め、BUSY は 0 回。パルス中に PC の LED が変わると、50 ms 以内に状態に出る。`set_addr` / `assert_line` を呼ばず、違反フラグなし |
| `test_kvm_ctrl_pcactive.c` | `test_during_a_switch_the_read_follows_board_addr`、`test_reads_follow_board_addr_through_a_timeout_revert`、`test_reads_in_every_state_a_switch_or_atx_goes_through`、`test_reads_in_the_unknown_state_right_after_boot` | (c) 切替中、読むチャンネルは、その時点の A0/A1（`set_addr` の前は元、後は目標）。`set_addr` の直後が目標の読み出し（出力の適用の後）。KVM ボタンを押している間も読める。タイムアウトの戻し（3 → 2）でも常に A0/A1 と同じ。UNKNOWN・切替・追従・ATX の各状態で、毎 tick ちょうど 1 回読める |
| `test_kvm_ctrl_pcactive.c` | `test_legacy_driver_busy_is_not_a_fault_and_the_display_resumes_after_the_pulse`、`test_contract_driver_reads_during_the_pulse_without_any_busy`、`test_legacy_busy_during_a_switch_button_press_is_also_harmless` | (d) 旧ドライバ（BUSY）: パルス中は毎 tick 再試行（BUSY が返る。間隔を進めない）、値は古いまま（無効にしない）、`age_ms` が増えて古さが分かる。フォールトにならず、違反フラグなし。パルスが終わった tick で読み直す。契約どおりのドライバでは BUSY が 0 回で、値が更新される。KVM ボタンの間も同じ |
| `test_kvm_ctrl_pcactive.c` | `test_read_failure_invalidates_only_the_board_addr_channel_and_keeps_the_interval`、`test_board_busy_keeps_the_old_value_without_a_fault_and_retries_every_tick` | (e) -1・-9・契約外の正は、そのチャンネルだけ無効にし（ほかは触れない）、間隔は進める（毎 tick で失敗を繰り返さない）。ボードの BUSY は、値を更新せず、無効にもせず、毎 tick 再試行する。直ったら読む |
| `test_kvm_ctrl_pcactive.c` | `test_addr_error_latches_the_fault_and_stops_reading`、`test_addr_error_during_an_atx_pulse_releases_the_line`、`test_no_read_after_another_fault_and_none_in_the_faulting_tick`、`test_no_read_when_init_failed_with_a_fault` | (e) `ERR_ADDR` は、読んだ tick が `ERR_FAULT` を返して `release_all` とラッチ（`KVM_CTRL_FAULT_PC_LED_ADDR`）。ATX のパルス中なら線を即座に離し、操作は中断。フォールトで終わった tick と、その後は読まない（`release_all` の再試行だけ）。init がフォールトでも読まない |
| `test_kvm_ctrl_pcactive.c` | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`、`test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval`、`test_periodic_poll_skip_follows_the_new_board_addr_after_a_switch`、`test_periodic_poll_skip_does_not_wait_for_idle`、`test_periodic_poll_does_not_skip_when_the_fast_read_is_disabled` | (g) 周期読み出しは、`board_addr` の番を飛ばして次のチャンネルへ進める（1 → 3 → 4 → 1）。飛ばした番も 1 回分の間隔を使う（1 → 3 が 200 ms、ほかは 100 ms）。最初の tick で番が `board_addr` なら飛ばし、次の間隔を待つ。切替の後は、新しい `board_addr` を飛ばし、元のチャンネルを読む。IDLE でなくても飛ばす（HAL は呼ばない）。高速が無効なら飛ばさない |
| `test_kvm_ctrl_pcactive.c` | `test_atx_outputs_do_not_depend_on_the_fast_read`、`test_atx_outputs_do_not_depend_on_the_fast_read_with_a_legacy_driver_or_failures`、`test_the_scenario_itself_is_not_trivial` | (h) ATX の安全: 電源・リセット・強制断・切替・タイムアウトの戻し・クールダウンの拒否を流した 3400 tick の、`set_addr` / `assert_line`（`max_ms` を含む）/ `release_*` の列（順序・引数・時刻・失敗の印）と、tick ごとの戻り値・状態・フォールト・操作の結果が、`pc_led_active_poll_ms` が 0 のときと 50 / 10 / 1 / 20 / 1000 のときで一致する（旧ドライバ、`read_pc_led` の -1 と BUSY の注入も）。シナリオが空振りでないこと（パルス 6 回以上、A0/A1 の変更 5 回以上、`release_all` なし） |
| `test_kvm_ctrl_fuzz.c` | 不変条件 11、12（`test_fuzz_atx_outputs_do_not_depend_on_the_fast_read`） | 上の説明 |

## 2. ミューテーションテスト

方法: `tools/test/mutate_kvm_ctrl.py` が、`components/` と `test/` をスクラッチにコピーし、`kvm_ctrl.c` の 1 か所を置換 -> 再ビルド -> `test_kvm_ctrl_init` / `_ops` / `_fault` / `_pcled` / `_pcpoll` / `_pcactive` / `_fuzz` を実行、を繰り返す(ミュータントの定義は `tools/test/kvm_ctrl_mutants.py`)。1 つでも失敗(アサーション、ASan/UBSan、クラッシュ、タイムアウト)すれば「殺した」。

```
UNITY_SRC=<取得済みの Unity のソース> python3 tools/test/mutate_kvm_ctrl.py <repo> <スクラッチ> tools/test/kvm_ctrl_mutants.py <結果.json> [ID ...]
```

(`UNITY_SRC` は省略可。ID を渡すとそのミュータントだけ実行するので、作業用のスクラッチを分けて並列に実行できる。段階 1 の実行は 4 並列。)

**結果**(実行した最終の 1 回。ミュータントを入れる前のベースラインは、全テスト成功):

| 実行した数 | 殺した数 | 生き残った数(すべて同値と判断) | ビルドエラー |
|---|---|---|---|
| 346 | 333 | 13 | 0 |

経緯(#195、2026-12-04): `pc_led_active_poll_ms`(表示中の PC の LED の高速読み出し)を足した。(1) `kvm_ctrl_read_pc_led` の HAL 呼び出しと戻り値の対応づけを `hal_read_pc_led`(static。公開 API の BUSY の検査は変えない)に分けたので、M165 の old 文字列(後続の関数の先頭)を直した。M241、M243、M244 は、`channel` / `pwr` / `hdd` が `hal_read_pc_led` で未使用になる(`-Werror`)ので、`(channel ? 1 : 1)` と `(void)pwr;` / `(void)hdd;` を使う書き方に直した(最初の実行でビルドエラーだった。直して再実行し、殺した。ビルドエラーを「殺した」には数えていない)。(2) 周期読み出しとの対応づけが 2 か所に増えた M271、M272、M275 から M279 は、周期読み出し側の文脈を含めて 1 回だけ現れる old 文字列に直した。M282、M283 は、`pc_led_enabled` の式の変更に合わせた(M282 は「高速の間隔だけが効く」、M283 は HAL を無視)。(3) 新しい挙動のミュータントを M288 から M347 の 60 個足した(間隔の比較・初回・`now_ms`、`board_addr` の対応づけ、状態に関係なく読む条件の 9 通り、BUSY・READ_FAILED・ERR_ADDR の扱い、フォールトの報告、フォールト中・時刻の更新前の読み出し、周期読み出しの飛ばし 10 通り、`pc_led_enabled`、既定値)。(4) 既存の 286 個と新しい 60 個の全 346 個を、4 並列で最初から実行した。**生き残ったのは 13 個(既存の同値 12 個と、新しい M291)で、ほかはすべて殺した**。新しい M291 は同値(下の 2.1)。最初の実行で M288 から M347 のうち 59 個を殺し、テストの追加は不要だった(ミュータントの設計の途中で、`set_addr` の直後の読み出しを固定する検査と、`board_addr` が 1 と 4 の全チャンネルの検査を、先にテストに入れた。M293 と M331 を殺すため)。

経緯(段階 1、2026-11-29): `KVM_BOARD_LINE_KVM` を `KVM_BOARD_LINE_KVM_1..4` に移し、`kvm_ctrl_read_pc_led` を足したので、(1) 文字列が合わなくなった M15、M19、M20、M36、M57、M58、M165 の old 文字列を新しいコードに合わせて直し、(2) 新しい挙動のミュータントを M191 から M266 の 75 個(M202 を除く。切替のボタンの対応づけと整合の検査 20 個、`read_pc_led` 周り 55 個)足し、(3) 全体(265 個)を最初から実行した。最初の実行(267 個)で生き残った新しいミュータントは 5 個、ビルドエラーは 3 個だった。
- ビルドエラー M15、M196、M203: `pending_line` の `out` が未使用になる(`-Werror`)ミュータントの書き方の問題。`(void)out;` を足して書き直し、殺した(ビルドエラーを「殺した」には数えない)。
- 生き残った M233、M234、M235(`read_pc_led` が ATX の準備中 / 切替の準備中 / 戻しの準備中を BUSY にしない): これらの状態では pending の操作もあるので、pending の検査が同じ結果を返し、状態の検査が冗長になっていた(防御の二重化)。同値ではなく、状態だけを書き換えて pending の操作・有効な線なしで全状態を試すテスト `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` を足して殺した。
- 生き残った M202(「`consistent` が KVM_1 だけ特別扱い」)と M267(`set_fault` が KVM_n の `asserted` を消さない): M202 は、`expect` が同じ `a0a1_channel` から決まるので、`expect == want` が常に成り立つ(切替の pending の有無だけが効く)ため同値。M267 は既存の M10 と同じ理由(ラッチ後は `read_pc_led` も `c->fault` の検査で先に戻る)で同値。どちらも M10 の重複なので、ミュータントから外した(265 個はこの後の数)。
- 外した後の全体の再実行(最終)の結果が上の表。

経緯(段階 1 の前): (1) クールダウンの起点を「受理」から「ATX 操作の終了(完了または中断)」に変えた際に、ミュータントの old 文字列を更新し、起点に関するミュータント(M182 から M189 の 8 個)を足して全体を実行し直した(189 個、177 個を殺し、12 個が同値)。(2) その後、ファズのモックの記録を tick ごとに空にする修正を入れ、`M190` を足して、**全体(190 個)を最初から実行し直した**のが上の結果。

**ファズの修正で確認したこと(M190 と max_ms の不変条件)**: `M190`(`line_max_ms` の上限が、起動から 60 秒経った後だけ外れる)を、修正前のファズ(記録が 20000 tick の序盤で満杯になる版)で実行すると**生き残った**(単体テストの時間は短いので見逃し、ファズの (4) の検査も、記録が満杯の tick では何も見ていなかった)。修正後のファズでは**殺した**。同じ修正前のファズで、上限を外す M21、M22、M23、M25 は、序盤の tick で検出できて殺していた(= 修正前のファズは、序盤は見ていて、後半を見ていなかった)。今回の実行で、ファズのテストだけが殺したミュータントは、M134(select が channel 5 を受理する)、M153(power が channel 0 を受理する)、M154(power が channel 5 を受理する)、M190 の 4 個で、前回の実行(M190 なし)と、ファズが殺すミュータントの結果は変わらなかった(前回は M134、M153、M154 の 3 個)。

経緯(変更前の、起点が「受理」だった版): 最初の実行(181 個)では、16 個が生き残り、9 個がビルドエラー(ミュータントの書き方の問題。-Werror の未使用警告。書き直した)だった。生き残ったもののうち 5 個は同値でなかったので、殺すテストを足した(下表)。残りは同値と判断した。テストを足した後に 181 個を最初から実行し直すと、170 個を殺し、11 個が生き残った(同値)。起点の変更後の実行では、同値のミュータントが 1 個(M161)増えた。

| 変更前の最初の実行で生き残ったミュータント | 足したテスト |
|---|---|
| M29(RESET が `press_ms` を使う) | `test_each_action_uses_its_own_configured_pulse_length`(既定値では偶然、press と reset の `max_ms` がどちらも 200 になって区別できなかった) |
| M65(ATX の完了判定が idle を見ない) | `test_atx_op_is_aborted_if_logic_leaves_atx_states_without_anomaly` |
| M80(`kvm_logic` の `INVALID_PARAM` の対応) | `test_logic_invalid_param_maps_to_invalid_param` |
| M102、M103(reset / force の上限がクランプ前の値) | `test_init_validates_pulse_lengths_and_margin` に、reset / force のクランプのケースを追加 |

### 2.1 同値のミュータント(13 個。12 個は段階 1 の前と同じ。理由の一部を、段階 1 の変更に合わせて直した。M291 は #195 で足した)

| ID | 変更箇所 | 同値の理由 |
|---|---|---|
| M09 | set_fault: overwrite fault_reason every time | `set_fault` は、フォールトが未ラッチのときにしか呼ばれない(ラッチ後の `tick` は先頭で戻り、`apply_outputs` の各失敗も 1 回で戻る)。`if (!c->fault)` で守っている二重のラッチは到達しないので、上書きしても最初の原因が残る |
| M10 | set_fault: asserted not reset | ラッチ後は `apply_outputs` が二度と呼ばれず、`asserted` は `kvm_ctrl_get_status` からも読まれない(`kvm_ctrl_read_pc_led` は `asserted` を読むが、`c->fault` の検査で先に戻る)。再初期化(再起動の模擬)は構造体全体を 0 にする |
| M26 | line_max_ms: cap compare >= (same value) | `sum == cap` のとき、`sum = cap` の代入は同じ値で、結果が変わらない |
| M48 | apply: addr change check ignores asserted | 手順 1 の後に `asserted != NO_LINE` なら `asserted == want`(かつ `want != NO_LINE`)なので、`want != NO_LINE` の条件だけで同じ集合になる(冗長な条件) |
| M68 | update_op: has_last_op check removed | `has_last_op == false` のとき `last_op` は、`op_pending`(`pending_line`、`read_pc_led` が使う)、`set_fault`、`get_status` のどれからも無視され(状態の報告は 0 を返す)、`record_op` が全フィールドを書き直す。`update_op` が空の `last_op.result` を書き換えても観測できない |
| M81 | map: default (unreachable) -> OK | `kvm_logic_request_*` は列挙された 6 個の `kvm_result_t` しか返さない(現在の `kvm_logic.c`)ので、`default` には到達しない |
| M83 | cooldown: boundary elapsed > interval | `elapsed == interval` のとき、`>` では残りの計算に進むが、その値は `interval - elapsed = 0` で、`>=` で 0 を返すのと同じ |
| M104 | init: kvm_logic_init failure ignored | `kvm_logic_init` が失敗すると `logic.config` は 0 のまま(`config_valid` が false)で、直後の `press_ms > logic.config.max_power_pulse_ms`(= 0)の検査が、必ず `INVALID_PARAM` で拒否する。明示的な検査は、理由を分かりやすくするための冗長な防御 |
| M110 | init: set_addr uses 1 (equivalent to logic initial output) | `kvm_logic_init` は初期出力の `a0a1_channel` を 1 に固定しているので、`initial` は常に 1 |
| M118 | tick: rewind check ignores ticked (first tick; equivalent) | 初回の `tick` では `c->now_ms == 0` なので、符号なしの `now_ms < 0` は常に偽。`ticked` の条件がなくても同じ |
| M132 | tick: logic stepped with now_ms+1 | `kvm_logic` の内部時刻は、すべて引数の `now_ms` から導出した相対値(経過時間の比較だけ)なので、全時刻を 1 ms ずらしても挙動は変わらない(初期値 0 のタイマーは最初の `step` で上書きされるか、LED が無効(unknown)のままで状態遷移に影響しない)。`kvm_ctrl` 自身の時刻(クールダウン)は別に `now_ms` を使う |
| M161 | power: cooldown not disarmed on accept | 受理できるのは `cooldown_remaining() == 0`(終了から `atx_min_interval_ms` 以上)のときだけで、経過時間は単調に増えるだけなので、受理時に `armed` を落とさなくても、実行中の `cooldown_ms` は 0 のまま。落とすのは、意図を明示するための冗長な処理 |
| M291 | active: board_addr range check removed (unreachable guard) | `poll_pc_led_active` の `board_addr` が 1..4 であることの検査(防御)。`board_addr` は、`kvm_ctrl_init` が `kvm_logic` の初期出力(1)で、`apply_outputs` が `kvm_logic` の出力(1..4 を検査済み。範囲外は `LOGIC_OUTPUT` のフォールト)で設定するので、フォールトでない tick で 1..4 以外にならない(フォールトなら `poll_pc_led_active` に届かない)。テストが `C.board_addr` を書き換えても、同じ tick の `apply_outputs` が `kvm_logic` の出力に直してから読む。到達しない |

### 2.2 殺したミュータントの一覧(333 個。同値の 13 個は 2.1)

「殺したテスト」は、失敗したテストのうち先頭の 2 つ(ほかにも落ちるものがあれば省略)。

| ID | 変更箇所 | 殺したテスト |
|---|---|---|
| M01 | default: atx_min_interval_ms = 0 (cooldown off) | `test_config_default_is_valid_and_within_limits`, `test_order_unknown_beats_mismatch_and_cooldown` |
| M02 | default: assert_margin_ms = 0 | `test_init_releases_all_then_sets_addr_1_even_when_board_already_at_1`, `test_init_forces_addr_1_when_board_was_elsewhere` |
| M03 | led_mask_to_raw: do not ignore bits 4-7 | `test_led_mask_to_raw`, `test_led_mask_upper_bits_are_ignored_by_tick` |
| M04 | led_mask_to_raw: 0x04 -> 4 | `test_led_mask_to_raw`, `test_boot_with_led_ch3_sets_addr_3_with_all_lines_high` |
| M05 | led_mask_to_raw: 0x08 -> 3 | `test_led_mask_to_raw`, `test_select_completes_when_idle_matches_target_after_tracking` |
| M06 | led_mask_to_raw: multi-lit -> 0 instead of 0xFF | `test_led_mask_to_raw` |
| M07 | led_mask_to_raw: 0x00 -> 0xFF | `test_led_mask_to_raw` |
| M08 | led_mask_to_raw: 0x02 -> 1 | `test_led_mask_to_raw`, `test_chattering_led_never_settles` |
| M11 | set_fault: abort only completed ops (== -> !=) | `test_fault_set_addr_during_select`, `test_fault_assert_line_kvm` |
| M12 | set_fault: pending op becomes COMPLETED | `test_fault_set_addr_during_select`, `test_fault_assert_line_kvm` |
| M13 | fault_and_release: no emergency release_all | `test_init_set_addr_failure_latches_fault_and_releases_all`, `test_fault_set_addr_during_select` |
| M14 | fault_and_release: do not latch | `test_init_set_addr_failure_latches_fault_and_releases_all`, `test_fault_set_addr_during_select` |
| M15 | pending_line: SELECT -> POWER | `test_select_full_sequence_and_trace`, `test_select_busy_while_switching_or_tracking` |
| M16 | pending_line: PRESS -> POWER_FORCE | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M17 | pending_line: FORCE -> POWER | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M18 | pending_line: RESET -> POWER | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M19 | pending_line: ignore result != PENDING (finished op justifies a line) | `test_finished_op_does_not_justify_a_line`, `test_read_does_not_disturb_later_switch` |
| M20 | pending_line: ignore has_last_op | `test_line_is_enabled_only_for_matching_pending_op`, `test_kvm_button_line_matches_a0a1_channel_and_needs_pending_select` |
| M21 | line_max_ms: no hard cap for POWER | `test_assert_max_ms_is_capped_at_hard_max`, `test_fuzz_invariants_without_hal_failures` |
| M22 | line_max_ms: no hard cap for FORCE | `test_assert_max_ms_is_capped_at_hard_max`, `test_fuzz_invariants_without_hal_failures` |
| M23 | line_max_ms: no hard cap for RESET | `test_assert_max_ms_is_capped_at_hard_max`, `test_fuzz_invariants_without_hal_failures` |
| M24 | line_max_ms: margin not added | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M25 | line_max_ms: sum not capped at all | `test_assert_max_ms_is_capped_at_hard_max`, `test_assert_max_ms_does_not_overflow_with_huge_margin` |
| M27 | line_max_ms: KVM pulse uses press_ms | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M28 | line_max_ms: FORCE uses press_ms | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M29 | line_max_ms: RESET uses press_ms | `test_each_action_uses_its_own_configured_pulse_length` |
| M30 | line_max_ms: sum as uint32 (wraps) | `test_assert_max_ms_does_not_overflow_with_huge_margin` |
| M31 | line_max_ms: default cap is not UINT32_MAX | `test_assert_max_ms_does_not_overflow_with_huge_margin` |
| M32 | apply: multiple-E check threshold > 2 | `test_fault_when_logic_enables_two_lines_including_the_matching_one` |
| M33 | apply: multiple-E check > 0 | `test_select_full_sequence_and_trace`, `test_select_busy_while_switching_or_tracking` |
| M34 | apply: a0a1 lower bound removed (0 accepted) | `test_fault_when_logic_a0a1_out_of_range` |
| M35 | apply: a0a1 > 4 -> > 5 (5 accepted) | `test_fault_when_logic_a0a1_out_of_range` |
| M36 | apply: KVM line without pending select allowed | `test_line_is_enabled_only_for_matching_pending_op`, `test_kvm_button_line_matches_a0a1_channel_and_needs_pending_select` |
| M37 | apply: RESET line without pending reset allowed | `test_line_is_enabled_only_for_matching_pending_op`, `test_pending_select_does_not_justify_an_atx_line` |
| M38 | apply: POWER line without pending press/force allowed | `test_line_is_enabled_only_for_matching_pending_op`, `test_pending_select_does_not_justify_an_atx_line` |
| M39 | apply: POWER allowed only for press (force faults) | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M40 | apply: e_power_low always maps to POWER (not force) | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M41 | apply: skip inconsistency fault | `test_line_is_enabled_only_for_matching_pending_op`, `test_kvm_button_line_matches_a0a1_channel_and_needs_pending_select` |
| M42 | apply: release even the wanted line each tick | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M43 | apply: asserted not cleared after release_line | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M44 | apply: release_line failure check <= 0 | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M45 | apply: release_line failure ignored | `test_fault_release_line_at_pulse_end`, `test_fault_release_line_at_anomaly` |
| M46 | apply: addr compare == instead of != | `test_boot_with_led_ch3_sets_addr_3_with_all_lines_high`, `test_dark_led_stays_unknown_and_outputs_nothing` |
| M47 | apply: addr change while asserted/with new line -> only &&  | `test_fault_when_kvm_button_moves_to_another_channel_while_pressed`, `test_fault_when_addr_changes_in_the_same_tick_as_a_new_line` |
| M49 | apply: addr change check ignores want | `test_fault_when_kvm_button_moves_to_another_channel_while_pressed`, `test_fault_when_addr_changes_in_the_same_tick_as_a_new_line` |
| M50 | apply: set_addr failure ignored | `test_fault_set_addr_during_select`, `test_fault_set_addr_during_manual_tracking` |
| M51 | apply: board_addr not updated after set_addr | `test_select_full_sequence_and_trace`, `test_select_already_selected_does_nothing` |
| M52 | apply: assert even if already asserted | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M53 | apply: assert_line failure ignored | `test_fault_assert_line_kvm`, `test_fault_assert_line_atx` |
| M54 | apply: asserted not recorded | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M55 | apply: assert_line max_ms = 0 | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M56 | apply: set_addr(channel) uses wrong value (board_addr) | `test_boot_with_led_ch3_sets_addr_3_with_all_lines_high`, `test_select_full_sequence_and_trace` |
| M57 | apply: e_kvm_low maps to RESET line | `test_select_full_sequence_and_trace`, `test_select_busy_while_switching_or_tracking` |
| M58 | apply: e_reset_low maps to the KVM_n line | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M59 | update_op: select resolved when not idle (== -> !=) | `test_select_full_sequence_and_trace`, `test_select_busy_while_switching_or_tracking` |
| M60 | update_op: select completed iff active != channel | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M61 | update_op: select always completed | `test_select_timeout_reverts_a0a1_and_aborts`, `test_select_overtaken_by_manual_switch_is_aborted` |
| M62 | update_op: ATX resolved during pulse (drop ATX_PULSE) | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M63 | update_op: ATX resolved during setup (drop ATX_WAIT_SETUP) | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M64 | update_op: ATX completion ignores anomaly flag | `test_power_with_anomaly_flag_at_the_end_is_not_completed` |
| M65 | update_op: ATX completion ignores idle (non-idle also completed) | `test_atx_op_is_aborted_if_logic_leaves_atx_states_without_anomaly` |
| M66 | update_op: ATX results swapped | `test_power_actions_use_right_line_max_ms_and_order`, `test_power_anomaly_during_pulse_releases_immediately` |
| M67 | update_op: do not skip decided ops (result != PENDING check removed) | `test_anomaly_flag_clears_when_next_pulse_starts`, `test_cooldown_boundary_is_exact` |
| M69 | record_op: pre-increment op_id | `test_select_full_sequence_and_trace`, `test_select_accepts_null_op_id` |
| M70 | record_op: op_id not advanced | `test_cooldown_boundary_is_exact`, `test_op_ids_increment_and_only_last_op_is_kept` |
| M71 | record_op: initial result COMPLETED | `test_select_full_sequence_and_trace`, `test_select_busy_while_switching_or_tracking` |
| M72 | record_op: has_last_op not set | `test_select_full_sequence_and_trace`, `test_select_accepts_null_op_id` |
| M73 | record_op: channel not stored | `test_select_full_sequence_and_trace`, `test_select_completes_when_idle_matches_target_after_tracking` |
| M74 | record_op: kind not stored | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M75 | record_op: op_id output not written | `test_select_full_sequence_and_trace`, `test_select_already_selected_does_nothing` |
| M76 | map: LOCKED -> BUSY | `test_order_locked_beats_cooldown` |
| M77 | map: SWITCHING -> ATX_LOCKED | `test_select_busy_while_switching_or_tracking`, `test_order_busy_beats_mismatch_and_cooldown` |
| M78 | map: MISMATCH -> BUSY | `test_power_channel_mismatch_outputs_nothing_and_does_not_consume_cooldown`, `test_order_mismatch_beats_locked_and_cooldown` |
| M79 | map: UNKNOWN_STATE -> BUSY | `test_power_is_rejected_in_unknown_state`, `test_order_unknown_beats_mismatch_and_cooldown` |
| M80 | map: INVALID_PARAM -> BUSY | `test_logic_invalid_param_maps_to_invalid_param` |
| M82 | cooldown: interval==0 check inverted | `test_order_unknown_beats_mismatch_and_cooldown`, `test_order_busy_beats_mismatch_and_cooldown` |
| M84 | cooldown: boundary elapsed >= interval - 1 | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M85 | cooldown: remaining returns elapsed | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M86 | cooldown: ignores armed flag | `test_status_right_after_init`, `test_power_actions_use_right_line_max_ms_and_order` |
| M87 | cooldown: remaining off by one | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M88 | init: set_addr pointer not required | `test_kvm_ctrl_init:crash/rc=1`, `test_kvm_ctrl_pcled:crash/rc=1` |
| M89 | init: assert_line pointer not required | `test_init_rejects_incomplete_hal_without_touching_hardware` |
| M90 | init: release_line pointer not required | `test_init_rejects_incomplete_hal_without_touching_hardware` |
| M91 | init: release_all pointer not required | `test_kvm_ctrl_init:crash/rc=1` |
| M92 | init: read_led_mask pointer not required | `test_init_rejects_incomplete_hal_without_touching_hardware` |
| M93 | init: video_sync pointer not required | `test_init_rejects_incomplete_hal_without_touching_hardware` |
| M94 | init: press_ms==0 allowed | `test_init_validates_pulse_lengths_and_margin` |
| M95 | init: press_ms bound uses unclamped logic max | `test_init_validates_pulse_lengths_and_margin` |
| M96 | init: press_ms bound off by one (>=) | `test_init_validates_pulse_lengths_and_margin`, `test_assert_max_ms_is_capped_at_hard_max` |
| M97 | init: reset_ms==0 allowed | `test_init_validates_pulse_lengths_and_margin` |
| M98 | init: reset_ms bound off by one (>=) | `test_init_validates_pulse_lengths_and_margin`, `test_assert_max_ms_is_capped_at_hard_max` |
| M99 | init: force_ms==0 allowed | `test_init_validates_pulse_lengths_and_margin` |
| M100 | init: force_ms bound off by one (>=) | `test_init_validates_pulse_lengths_and_margin`, `test_assert_max_ms_is_capped_at_hard_max` |
| M101 | init: margin==0 allowed | `test_init_validates_pulse_lengths_and_margin` |
| M102 | init: reset_ms bound uses unclamped logic max | `test_init_validates_pulse_lengths_and_margin` |
| M103 | init: force_ms bound uses unclamped logic max | `test_init_validates_pulse_lengths_and_margin` |
| M105 | init: release_all failure ignored | `test_init_release_all_failure_latches_fault_and_skips_set_addr` |
| M106 | init: release_all failure -> emergency release too | `test_init_release_all_failure_latches_fault_and_skips_set_addr` |
| M107 | init: set_addr(initial) skipped | `test_init_releases_all_then_sets_addr_1_even_when_board_already_at_1`, `test_init_forces_addr_1_when_board_was_elsewhere` |
| M108 | init: set_addr failure -> no emergency release | `test_init_set_addr_failure_latches_fault_and_releases_all` |
| M109 | init: board_addr not recorded | `test_boot_with_led_ch3_sets_addr_3_with_all_lines_high`, `test_dark_led_stays_unknown_and_outputs_nothing` |
| M111 | init: next_op_id starts at 0 | `test_select_full_sequence_and_trace`, `test_select_accepts_null_op_id` |
| M112 | init: set_addr failure not latched (returns FAULT only) | `test_init_set_addr_failure_latches_fault_and_releases_all` |
| M113 | init: initialized flag not set | `test_init_releases_all_then_sets_addr_1_even_when_board_already_at_1`, `test_init_release_all_failure_latches_fault_and_skips_set_addr` |
| M114 | tick: latched tick does not retry release_all | `test_init_release_all_failure_latches_fault_and_skips_set_addr`, `test_fault_set_addr_during_select` |
| M115 | tick: latched tick returns OK | `test_init_release_all_failure_latches_fault_and_skips_set_addr`, `test_init_set_addr_failure_latches_fault_and_releases_all` |
| M116 | tick: latch check removed (kvm_logic output applied after fault) | `test_init_release_all_failure_latches_fault_and_skips_set_addr`, `test_init_set_addr_failure_latches_fault_and_releases_all` |
| M117 | tick: rewind check uses <= | `test_time_rewind_latches_fault`, `test_time_does_not_rewind_with_equal_or_large_jumps` |
| M119 | tick: rewind check removed | `test_time_rewind_latches_fault`, `test_time_does_not_rewind_with_equal_or_large_jumps` |
| M120 | tick: rewind -> no emergency release_all | `test_time_rewind_latches_fault` |
| M121 | tick: now_ms not stored | `test_anomaly_flag_clears_when_next_pulse_starts`, `test_cooldown_boundary_is_exact` |
| M122 | tick: ticked not stored | `test_time_rewind_latches_fault`, `test_time_does_not_rewind_with_equal_or_large_jumps` |
| M123 | tick: read_led failure ignored | `test_fault_read_led_while_idle`, `test_fault_read_led_while_line_is_asserted` |
| M124 | tick: read_led failure -> no emergency release_all | `test_fault_read_led_while_idle`, `test_fault_read_led_while_line_is_asserted` |
| M125 | tick: video_sync not sanitised | `test_video_sync_is_read_every_tick_and_reported` |
| M126 | tick: last_sync not stored | `test_video_sync_is_read_every_tick_and_reported`, `test_status_reports_lock_anomaly_cooldown_and_sync` |
| M127 | tick: video_sync not passed to kvm_logic | `test_select_overtaken_by_manual_switch_is_aborted`, `test_select_completes_when_idle_matches_target_after_tracking` |
| M128 | tick: led mask not converted (raw = mask) | `test_boot_with_led_ch3_sets_addr_3_with_all_lines_high`, `test_multi_lit_led_is_unknown` |
| M129 | tick: apply failure ignored (returns OK) | `test_fault_set_addr_during_select`, `test_fault_set_addr_during_manual_tracking` |
| M130 | tick: update_op before apply | `test_fault_release_line_at_pulse_end`, `test_line_is_enabled_only_for_matching_pending_op` |
| M131 | tick: update_op skipped | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M133 | select: channel 0 accepted | `test_order_invalid_params_beat_everything`, `test_fuzz_invariants_without_hal_failures` |
| M134 | select: channel 5 accepted | `test_fuzz_invariants_without_hal_failures`, `test_fuzz_invariants_with_hal_failures` |
| M135 | select: fault check removed | `test_fault_set_addr_during_select`, `test_fault_set_addr_during_manual_tracking` |
| M136 | select: unknown pre-check removed | `test_select_unknown_state_is_distinguished`, `test_fuzz_invariants_without_hal_failures` |
| M137 | select: already_selected compare inverted | `test_select_full_sequence_and_trace`, `test_select_rejects_invalid_channels` |
| M138 | select: already_selected ignores idle | `test_select_busy_while_switching_or_tracking`, `test_fuzz_invariants_without_hal_failures` |
| M139 | select: already_selected removed | `test_select_already_selected_does_nothing`, `test_op_ids_increment_and_only_last_op_is_kept` |
| M140 | select: kvm_logic failure ignored | `test_select_busy_while_switching_or_tracking`, `test_led_chatter_during_idle_never_outputs_and_blocks_requests` |
| M141 | select: op recorded with POWER_PRESS kind | `test_select_full_sequence_and_trace`, `test_select_busy_while_switching_or_tracking` |
| M142 | select: op_id not cleared on entry | `test_init_rejects_incomplete_hal_without_touching_hardware`, `test_select_rejects_invalid_channels` |
| M143 | select: NOT_READY check removed | `test_init_rejects_incomplete_hal_without_touching_hardware` |
| M144 | power: PRESS maps to RESET target | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M145 | power: RESET maps to POWER target | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M146 | power: FORCE maps to POWER target | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M147 | power: PRESS records RESET kind | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M148 | power: FORCE records PRESS kind | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M149 | power: PRESS uses reset_ms | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M150 | power: RESET uses press_ms | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M151 | power: FORCE uses press_ms | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M152 | power: fault check removed | `test_fault_set_addr_during_select`, `test_fault_set_addr_during_manual_tracking` |
| M153 | power: channel 0 accepted (range check removed lower bound) | `test_fuzz_invariants_with_hal_failures` |
| M154 | power: channel 5 accepted | `test_fuzz_invariants_with_hal_failures` |
| M155 | power: kvm_logic failure ignored | `test_select_busy_while_switching_or_tracking`, `test_power_channel_mismatch_outputs_nothing_and_does_not_consume_cooldown` |
| M156 | power: cooldown always rejects | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M157 | power: cooldown check removed | `test_order_locked_beats_cooldown`, `test_order_mismatch_beats_cooldown_without_tick_in_between` |
| M158 | power: cooldown checked before kvm_logic (order) | `test_order_unknown_beats_mismatch_and_cooldown`, `test_order_busy_beats_mismatch_and_cooldown` |
| M159 | power: accepted trial not committed | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M160 | power: request applied to real logic before cooldown check | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M162 | update_op: end time not recorded | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M163 | update_op: cooldown starts at time 0 | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M164 | power: cooldown starts at acceptance (old behaviour) | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M165 | power: op recorded with SELECT kind | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M166 | power: op_id not cleared on entry | `test_power_channel_mismatch_outputs_nothing_and_does_not_consume_cooldown`, `test_power_rejects_invalid_parameters` |
| M167 | map_state: TRACKING -> SWITCHING | `test_select_busy_while_switching_or_tracking`, `test_select_overtaken_by_manual_switch_is_aborted` |
| M168 | map_state: ATX -> IDLE | `test_power_actions_use_right_line_max_ms_and_order`, `test_each_action_uses_its_own_configured_pulse_length` |
| M169 | map_state: SWITCH_REVERT_SETUP -> TRACKING | `test_select_full_sequence_and_trace`, `test_status_state_mapping_covers_every_logic_state` |
| M170 | map_state: UNKNOWN -> IDLE | `test_status_right_after_init`, `test_boot_with_led_ch3_sets_addr_3_with_all_lines_high` |
| M171 | status: active_channel not zeroed when unknown | `test_status_state_mapping_covers_every_logic_state` |
| M172 | status: active_channel zeroed when idle too | `test_boot_with_led_ch3_sets_addr_3_with_all_lines_high`, `test_boot_with_led_ch1_does_not_set_addr_again` |
| M173 | status: atx_locked inverted | `test_status_right_after_init`, `test_boot_with_led_ch1_does_not_set_addr_again` |
| M174 | status: atx_anomaly always false | `test_power_anomaly_during_pulse_releases_immediately`, `test_power_anomaly_before_assert_never_asserts` |
| M175 | status: video_sync always UNKNOWN | `test_video_sync_is_read_every_tick_and_reported`, `test_status_reports_lock_anomaly_cooldown_and_sync` |
| M176 | status: fault_reason not reported | `test_init_release_all_failure_latches_fault_and_skips_set_addr`, `test_init_set_addr_failure_latches_fault_and_releases_all` |
| M177 | status: fault not reported | `test_init_release_all_failure_latches_fault_and_skips_set_addr`, `test_init_set_addr_failure_latches_fault_and_releases_all` |
| M178 | status: cooldown_ms not reported | `test_order_unknown_beats_mismatch_and_cooldown`, `test_order_busy_beats_mismatch_and_cooldown` |
| M179 | status: has_last_op always true | `test_status_right_after_init`, `test_select_rejects_invalid_channels` |
| M180 | status: last_op not zeroed when absent | `test_status_right_after_init` |
| M181 | status: NULL status accepted | `test_kvm_ctrl_init:crash/rc=1` |
| M182 | update_op: cooldown never armed | `test_order_unknown_beats_mismatch_and_cooldown`, `test_order_busy_beats_mismatch_and_cooldown` |
| M183 | update_op: only completed ops start the cooldown | `test_cooldown_counts_from_an_aborted_op` |
| M184 | update_op: select ops start the cooldown too | `test_cooldown_does_not_count_while_a_select_runs_or_after_it`, `test_cooldown_does_not_apply_to_select_and_select_does_not_start_it` |
| M185 | update_op: cooldown counted while the pulse runs | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M186 | cooldown: armed check inverted | `test_status_right_after_init`, `test_power_actions_use_right_line_max_ms_and_order` |
| M187 | update_op: end time off by one (now - 1) | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M188 | update_op: end time off by one (now + 1) | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M189 | update_op: cooldown armed before the op result is decided (inside pending branch) | `test_cooldown_boundary_is_exact`, `test_cooldown_counts_from_the_end_of_a_force_pulse` |
| M190 | line_max_ms: hard cap dropped after 60 s of uptime | `test_fuzz_invariants_without_hal_failures`, `test_fuzz_invariants_with_hal_failures` |
| M191 | kvm_line_for_channel: off by one (channel - 1 -> channel) | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M192 | kvm_line_for_channel: off by one the other way (channel - 2) | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M193 | kvm_line_for_channel: reversed (KVM_4 - channel + 1) | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M194 | kvm_line_for_channel: always KVM_1 | `test_select_presses_only_the_target_channel_button`, `test_select_timeout_revert_presses_no_extra_button` |
| M195 | kvm_line_for_channel: wrong line (KVM_BOARD_LINE_POWER) | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M196 | pending_line: SELECT line from last_op.channel (not a0a1_channel) | `test_kvm_button_follows_a0a1_channel_not_the_op_channel`, `test_kvm_button_line_matches_a0a1_channel_and_needs_pending_select` |
| M197 | apply: KVM want from last_op.channel (not a0a1_channel) | `test_kvm_button_follows_a0a1_channel_not_the_op_channel`, `test_kvm_button_line_matches_a0a1_channel_and_needs_pending_select` |
| M198 | apply: KVM want from board_addr (not a0a1_channel) | `test_fault_when_kvm_button_moves_to_another_channel_while_pressed` |
| M199 | apply: pending POWER press also justifies the KVM button | `test_line_is_enabled_only_for_matching_pending_op`, `test_kvm_button_line_matches_a0a1_channel_and_needs_pending_select` |
| M200 | apply: pending select justifies the RESET line | `test_line_is_enabled_only_for_matching_pending_op`, `test_pending_select_does_not_justify_an_atx_line` |
| M201 | apply: any pending op justifies the POWER line | `test_line_is_enabled_only_for_matching_pending_op`, `test_pending_select_does_not_justify_an_atx_line` |
| M203 | pending_line: SELECT returns NO_LINE | `test_select_full_sequence_and_trace`, `test_select_busy_while_switching_or_tracking` |
| M204 | line_max_ms: KVM_1 not given the KVM pulse length | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M205 | line_max_ms: KVM_2 not given the KVM pulse length | `test_select_presses_only_the_target_channel_button` |
| M206 | line_max_ms: KVM_3 not given the KVM pulse length | `test_select_presses_only_the_target_channel_button` |
| M207 | line_max_ms: KVM_4 not given the KVM pulse length | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M208 | line_max_ms: KVM_4 uses reset_ms | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M209 | line_max_ms: KVM_n capped at the POWER hard max | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M210 | apply: A0/A1 check skipped when a KVM button is wanted | `test_fault_when_kvm_button_moves_to_another_channel_while_pressed` |
| M211 | apply: KVM button moved to another channel while pressed is not released first (asserted kept) | `test_select_full_sequence_and_trace`, `test_select_timeout_reverts_a0a1_and_aborts` |
| M212 | read_pc_led: NULL ctrl check removed | `test_kvm_ctrl_pcled:crash/rc=1` |
| M213 | read_pc_led: NOT_READY check removed | `test_not_ready_when_not_initialized` |
| M214 | read_pc_led: NOT_READY checked after the argument check | `test_not_ready_when_not_initialized` |
| M215 | read_pc_led: NULL pwr accepted | `test_kvm_ctrl_pcled:crash/rc=1` |
| M216 | read_pc_led: NULL hdd accepted | `test_kvm_ctrl_pcled:crash/rc=1` |
| M217 | read_pc_led: channel 0 accepted | `test_invalid_params`, `test_not_supported_when_hal_has_no_read_pc_led` |
| M218 | read_pc_led: channel 5 accepted | `test_invalid_params`, `test_fuzz_invariants_without_hal_failures` |
| M219 | read_pc_led: channel 4 rejected (>= 4) | `test_invalid_params`, `test_success_returns_values_and_restores_addr` |
| M220 | read_pc_led: NOT_SUPPORTED check removed | `test_kvm_ctrl_pcled:crash/rc=1` |
| M221 | read_pc_led: NOT_SUPPORTED returns INVALID_PARAM | `test_not_supported_when_hal_has_no_read_pc_led`, `test_not_supported_takes_priority_over_fault` |
| M222 | read_pc_led: NOT_SUPPORTED returns BUSY | `test_not_supported_when_hal_has_no_read_pc_led`, `test_not_supported_takes_priority_over_fault` |
| M223 | read_pc_led: fault check removed | `test_fault_latched_returns_fault_without_hal`, `test_hal_addr_error_latches_fault_and_releases_all` |
| M224 | read_pc_led: fault checked before NOT_SUPPORTED | `test_not_supported_takes_priority_over_fault` |
| M225 | read_pc_led: fault returns BUSY | `test_fault_latched_returns_fault_without_hal`, `test_hal_addr_error_latches_fault_and_releases_all` |
| M226 | read_pc_led: IDLE check removed | `test_busy_in_every_non_idle_state_and_hal_not_called`, `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M227 | read_pc_led: asserted-line check removed | `test_busy_when_a_line_is_asserted_even_if_idle` |
| M228 | read_pc_led: pending-op check removed | `test_busy_when_an_operation_is_pending_even_if_idle` |
| M229 | read_pc_led: busy only in the switch states | `test_busy_in_every_non_idle_state_and_hal_not_called`, `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M230 | read_pc_led: busy only in the ATX states | `test_busy_in_every_non_idle_state_and_hal_not_called`, `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M231 | read_pc_led: UNKNOWN is not busy | `test_busy_in_every_non_idle_state_and_hal_not_called`, `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M232 | read_pc_led: manual tracking is not busy | `test_busy_in_every_non_idle_state_and_hal_not_called`, `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M233 | read_pc_led: ATX setup is not busy | `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M234 | read_pc_led: switch setup is not busy | `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M235 | read_pc_led: switch revert setup is not busy | `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M236 | read_pc_led: busy check returns OK without calling the HAL | `test_busy_in_every_non_idle_state_and_hal_not_called`, `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M237 | read_pc_led: busy check returns READ_FAILED | `test_busy_in_every_non_idle_state_and_hal_not_called`, `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M238 | read_pc_led: busy check latches a fault | `test_busy_in_every_non_idle_state_and_hal_not_called`, `test_busy_for_every_non_idle_logic_state_without_pending_op_or_line` |
| M239 | read_pc_led: outputs not cleared on entry (pwr) | `test_invalid_params`, `test_not_ready_when_not_initialized` |
| M240 | read_pc_led: outputs not cleared on entry (hdd) | `test_invalid_params`, `test_not_ready_when_not_initialized` |
| M241 | read_pc_led: HAL called with channel 1 | `test_success_returns_values_and_restores_addr`, `test_hal_read_failure_is_read_failed_and_not_a_fault` |
| M242 | read_pc_led: HAL outputs swapped | `test_success_returns_values_and_restores_addr`, `test_fuzz_invariants_without_hal_failures` |
| M243 | read_pc_led: pwr value not returned | `test_success_returns_values_and_restores_addr`, `test_hal_read_failure_is_read_failed_and_not_a_fault` |
| M244 | read_pc_led: hdd value not returned | `test_success_returns_values_and_restores_addr`, `test_hal_read_failure_is_read_failed_and_not_a_fault` |
| M245 | read_pc_led: pwr returns hdd | `test_success_returns_values_and_restores_addr`, `test_fuzz_invariants_without_hal_failures` |
| M246 | read_pc_led: hdd returns pwr | `test_success_returns_values_and_restores_addr`, `test_fuzz_invariants_without_hal_failures` |
| M247 | read_pc_led: success is r >= 0 (positive accepted) | `test_hal_read_failure_is_read_failed_and_not_a_fault` |
| M248 | read_pc_led: HAL BUSY -> READ_FAILED | `test_hal_busy_is_busy_and_not_a_fault`, `test_real_mock_busy_when_a_board_line_is_active` |
| M249 | read_pc_led: HAL BUSY latches a fault | `test_hal_busy_is_busy_and_not_a_fault`, `test_real_mock_busy_when_a_board_line_is_active` |
| M250 | read_pc_led: HAL BUSY check removed (falls to READ_FAILED) | `test_hal_busy_is_busy_and_not_a_fault`, `test_real_mock_busy_when_a_board_line_is_active` |
| M251 | read_pc_led: HAL ERR_ADDR -> READ_FAILED (no fault) | `test_hal_addr_error_latches_fault_and_releases_all`, `test_hal_addr_error_with_failing_release_all_still_latches` |
| M252 | read_pc_led: HAL ERR_ADDR latches without release_all | `test_hal_addr_error_latches_fault_and_releases_all` |
| M253 | read_pc_led: HAL ERR_ADDR releases but does not latch | `test_hal_addr_error_latches_fault_and_releases_all`, `test_hal_addr_error_with_failing_release_all_still_latches` |
| M254 | read_pc_led: HAL ERR_ADDR latches with the wrong reason | `test_hal_addr_error_latches_fault_and_releases_all`, `test_hal_addr_error_with_failing_release_all_still_latches` |
| M255 | read_pc_led: HAL ERR_ADDR returns BUSY after latching | `test_hal_addr_error_latches_fault_and_releases_all`, `test_hal_addr_error_with_failing_release_all_still_latches` |
| M256 | read_pc_led: HAL ERR_ADDR returns READ_FAILED after latching | `test_hal_addr_error_latches_fault_and_releases_all`, `test_hal_addr_error_with_failing_release_all_still_latches` |
| M257 | read_pc_led: every HAL failure latches a fault | `test_hal_read_failure_is_read_failed_and_not_a_fault`, `test_mock_fail_nth_is_read_failed_once` |
| M258 | read_pc_led: -1 (read failure) latches a fault | `test_hal_read_failure_is_read_failed_and_not_a_fault`, `test_mock_fail_nth_is_read_failed_once` |
| M259 | read_pc_led: read failure returns FAULT without latching | `test_hal_read_failure_is_read_failed_and_not_a_fault`, `test_mock_fail_nth_is_read_failed_once` |
| M260 | read_pc_led: read failure returns BUSY | `test_hal_read_failure_is_read_failed_and_not_a_fault`, `test_mock_fail_nth_is_read_failed_once` |
| M261 | read_pc_led: board_addr set to channel after success | `test_success_returns_values_and_restores_addr`, `test_fuzz_invariants_without_hal_failures` |
| M262 | read_pc_led: board_addr set to channel after a failure | `test_hal_read_failure_is_read_failed_and_not_a_fault`, `test_fuzz_invariants_without_hal_failures` |
| M263 | read_pc_led: kvm_ctrl restores A0/A1 itself (set_addr) | `test_success_returns_values_and_restores_addr`, `test_read_does_not_disturb_later_switch` |
| M264 | read_pc_led: kvm_ctrl calls set_addr(channel) before reading | `test_success_returns_values_and_restores_addr`, `test_read_does_not_disturb_later_switch` |
| M265 | read_pc_led: HAL ctx not passed | `test_kvm_ctrl_pcled:crash/rc=1`, `test_kvm_ctrl_fuzz:crash/rc=1` |
| M266 | init: read_pc_led pointer required (must be optional) | `test_not_supported_when_hal_has_no_read_pc_led`, `test_not_supported_takes_priority_over_fault` |
| M267 | poll_pc_led: poll_ms == 0 does not disable | `test_real_mock_busy_when_a_board_line_is_active`, `test_disabled_by_default` |
| M268 | poll_pc_led: read on every tick (no interval) | `test_round_robin_one_channel_per_interval`, `test_not_read_before_interval_elapsed`, `test_read_failure_invalidates_channel_and_advances` |
| M269 | poll_pc_led: interval compare <= (exact interval does not read) | `test_not_read_before_interval_elapsed` |
| M270 | poll_pc_led: first read waits for one interval | `test_not_read_before_interval_elapsed` |
| M271 | poll_pc_led: channel order not advanced after a read | `test_round_robin_one_channel_per_interval`, `test_values_and_age_in_status`, `test_board_busy_retries_next_tick_without_advancing`, `test_read_failure_invalidates_channel_and_advances` |
| M272 | poll_pc_led: channel order wraps at 3 | `test_round_robin_one_channel_per_interval`, `test_values_and_age_in_status`, `test_read_failure_invalidates_channel_and_advances` |
| M273 | poll_pc_led: BUSY advances the order and the interval | `test_not_read_before_interval_elapsed`, `test_board_busy_retries_next_tick_without_advancing`, `test_addr_restore_failure_latches_fault` |
| M274 | poll_pc_led: a fault is not reported to the tick | `test_addr_restore_failure_latches_fault` |
| M275 | poll_pc_led: a failed read keeps the old value valid | `test_read_failure_invalidates_channel_and_advances` |
| M276 | poll_pc_led: a failed read does not advance | `test_read_failure_invalidates_channel_and_advances` |
| M277 | poll_pc_led: hdd stored from pwr | `test_values_and_age_in_status` |
| M278 | poll_pc_led: pwr stored from hdd | `test_values_and_age_in_status` |
| M279 | poll_pc_led: read time not stored | `test_values_and_age_in_status` |
| M280 | poll_pc_led: last poll time not updated | `test_round_robin_one_channel_per_interval`, `test_not_read_before_interval_elapsed`, `test_read_failure_invalidates_channel_and_advances` |
| M281 | tick: poll result ignored (fault not returned) | `test_addr_restore_failure_latches_fault` |
| M282 | get_status: pc_led_enabled ignores the periodic interval (only the fast one counts) | `test_values_and_age_in_status`, `test_age_is_per_channel` |
| M283 | get_status: pc_led_enabled ignores the HAL | `test_disabled_when_hal_has_no_read_pc_led`, `test_pc_led_enabled_follows_either_interval_and_the_hal` |
| M284 | get_status: age_ms not capped | `test_age_saturates_at_uint32_max` |
| M285 | get_status: invalid channels reported as valid | `test_read_failure_invalidates_channel_and_advances` |
| M286 | get_status: age counted from the poll time, not the read time | `test_age_is_per_channel` |
| M287 | default: pc_led_poll_ms on by default | `test_real_mock_busy_when_a_board_line_is_active`, `test_disabled_by_default` |
| M288 | active: interval 0 does not disable | `test_disabled_by_default`, `test_round_robin_one_channel_per_interval` |
| M289 | active: HAL NULL is not checked | `test_kvm_ctrl_pcactive:crash/rc=1` |
| M290 | active: gated by the periodic interval instead | `test_round_robin_one_channel_per_interval`, `test_not_read_before_interval_elapsed` |
| M292 | active: board_addr 1 is not read | `test_reads_each_displayed_channel_1_to_4`, `test_first_read_is_at_the_first_tick_then_one_interval_later` |
| M293 | active: board_addr 4 is not read | `test_reads_each_displayed_channel_1_to_4`, `test_reads_in_every_state_a_switch_or_atx_goes_through` |
| M294 | active: read on every tick (no interval) | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_first_read_is_at_the_first_tick_then_one_interval_later` |
| M295 | active: interval compare <= (exact interval does not read) | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M296 | active: first read waits for one interval | `test_first_read_is_at_the_first_tick_then_one_interval_later`, `test_interval_is_counted_from_now_ms_not_from_the_tick_count` |
| M297 | active: interval taken from the periodic setting | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_first_read_is_at_the_first_tick_then_one_interval_later` |
| M298 | active: interval counted from the periodic last time | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_first_read_is_at_the_first_tick_then_one_interval_later` |
| M299 | active: interval compare uses > (reads only inside the interval) | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_first_read_is_at_the_first_tick_then_one_interval_later` |
| M300 | active: channel index = board_addr % 4 | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M301 | active: HAL called with channel 1 | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M302 | active: HAL called with the 0-based index | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M303 | active: HAL called with the next channel | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M304 | active: ERR_ADDR-safe read goes through the public API (BUSY unless IDLE) | `test_first_read_is_at_the_first_tick_then_one_interval_later`, `test_interval_is_counted_from_now_ms_not_from_the_tick_count` |
| M305 | active: a read does not mark the channel valid | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M306 | active: hdd stored from pwr | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M307 | active: pwr stored from hdd | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M308 | active: read time not stored | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M309 | active: a failed read keeps the old value valid | `test_read_failure_invalidates_only_the_board_addr_channel_and_keeps_the_interval` |
| M310 | active: a failed read does not advance the interval | `test_read_failure_invalidates_only_the_board_addr_channel_and_keeps_the_interval` |
| M311 | active: BUSY advances the interval | `test_legacy_driver_busy_is_not_a_fault_and_the_display_resumes_after_the_pulse`, `test_board_busy_keeps_the_old_value_without_a_fault_and_retries_every_tick` |
| M312 | active: BUSY invalidates the channel (every non-fault failure) | `test_legacy_driver_busy_is_not_a_fault_and_the_display_resumes_after_the_pulse`, `test_board_busy_keeps_the_old_value_without_a_fault_and_retries_every_tick` |
| M313 | active: a fault is not reported to the tick | `test_addr_error_latches_the_fault_and_stops_reading` |
| M314 | active: BUSY reports a fault code to the tick | `test_addr_error_latches_the_fault_and_stops_reading`, `test_atx_outputs_do_not_depend_on_the_fast_read_with_a_legacy_driver_or_failures` |
| M315 | active: last read time not updated | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_first_read_is_at_the_first_tick_then_one_interval_later` |
| M316 | active: polled flag not set (the first interval is never counted) | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_first_read_is_at_the_first_tick_then_one_interval_later` |
| M317 | active: updates the periodic last time instead | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_first_read_is_at_the_first_tick_then_one_interval_later` |
| M318 | active: also advances the periodic order | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`, `test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval` |
| M319 | active: not read unless kvm_logic is IDLE | `test_first_read_is_at_the_first_tick_then_one_interval_later`, `test_interval_is_counted_from_now_ms_not_from_the_tick_count` |
| M320 | active: not read while an operation is pending | `test_reads_while_an_atx_pulse_is_active`, `test_reads_while_each_atx_action_pulses` |
| M321 | active: not read while a line is active | `test_reads_while_an_atx_pulse_is_active`, `test_reads_while_each_atx_action_pulses` |
| M322 | active: not read in the ATX states | `test_reads_while_an_atx_pulse_is_active`, `test_reads_while_each_atx_action_pulses` |
| M323 | active: not read in the UNKNOWN state | `test_first_read_is_at_the_first_tick_then_one_interval_later`, `test_interval_is_counted_from_now_ms_not_from_the_tick_count` |
| M324 | active: not read while a KVM button is pressed | `test_during_a_switch_the_read_follows_board_addr`, `test_reads_in_every_state_a_switch_or_atx_goes_through` |
| M325 | active: not read while switching (any switch state) | `test_during_a_switch_the_read_follows_board_addr`, `test_reads_follow_board_addr_through_a_timeout_revert` |
| M326 | active: not read while tracking a manual switch | `test_reads_in_every_state_a_switch_or_atx_goes_through`, `test_fuzz_invariants_without_hal_failures` |
| M327 | active: not read in the switch setup states | `test_during_a_switch_the_read_follows_board_addr`, `test_reads_in_every_state_a_switch_or_atx_goes_through` |
| M328 | active: kvm_ctrl touches A0/A1 (set_addr) before reading | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_while_an_atx_pulse_is_active` |
| M329 | active: kvm_ctrl releases the lines before reading | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_while_an_atx_pulse_is_active` |
| M330 | tick: fast read result ignored (fault not returned) | `test_addr_error_latches_the_fault_and_stops_reading` |
| M331 | tick: fast read before apply_outputs (board_addr not decided yet) | `test_during_a_switch_the_read_follows_board_addr`, `test_board_busy_keeps_the_old_value_without_a_fault_and_retries_every_tick` |
| M332 | tick: fast read is not made at all | `test_reads_only_the_board_addr_channel_at_the_interval`, `test_reads_each_displayed_channel_1_to_4` |
| M333 | tick: fast read also while faulted | `test_addr_error_latches_the_fault_and_stops_reading`, `test_no_read_after_another_fault_and_none_in_the_faulting_tick` |
| M334 | tick: fast read before the time is updated | `test_board_busy_keeps_the_old_value_without_a_fault_and_retries_every_tick`, `test_fuzz_invariants_without_hal_failures` |
| M335 | poll_pc_led: board_addr turn is read (no skip) | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`, `test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval` |
| M336 | poll_pc_led: skip even when the fast read is disabled | `test_round_robin_one_channel_per_interval`, `test_not_read_before_interval_elapsed` |
| M337 | poll_pc_led: skip only when the fast read is disabled | `test_round_robin_one_channel_per_interval`, `test_not_read_before_interval_elapsed` |
| M338 | poll_pc_led: skip compares board_addr with the 0-based index | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`, `test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval` |
| M339 | poll_pc_led: skip gated by the periodic setting instead of the fast one | `test_round_robin_one_channel_per_interval`, `test_not_read_before_interval_elapsed` |
| M340 | poll_pc_led: skip does not advance the order | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`, `test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval` |
| M341 | poll_pc_led: skip does not advance the interval | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`, `test_periodic_poll_skip_does_not_wait_for_idle` |
| M342 | poll_pc_led: skip does not mark the poll as started | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`, `test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval` |
| M343 | poll_pc_led: skip advances by two channels | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`, `test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval` |
| M344 | poll_pc_led: skip waits for IDLE (returns early unless idle) | `test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval`, `test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval` |
| M345 | get_status: pc_led_enabled requires both intervals | `test_values_and_age_in_status`, `test_age_is_per_channel` |
| M346 | get_status: pc_led_enabled ignores the fast interval (only the periodic one counts) | `test_pc_led_enabled_follows_either_interval_and_the_hal`, `test_reads_only_the_board_addr_channel_at_the_interval` |
| M347 | default: pc_led_active_poll_ms on by default | `test_disabled_by_default`, `test_round_robin_one_channel_per_interval` |
