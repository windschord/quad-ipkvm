# kvm_api / http_guard(KVM 追加分)のテストとミューテーションテストの結果

作成: 2026-11-10(Issue #85、C-5b)。`components/kvm_api`(純 C: ボディの厳密な解析、状態 JSON、結果の HTTP 対応、`/ws` の `0x83` KVM_STATE のエンコーダ)と、`http_guard_decide` の KVM 用パスのホスト単体テストの構成と、ミューテーションテストの結果。シナリオとテストの対応は `docs/KVM_LOGIC_SCENARIOS.md` の 6 章。

## 1. テストの構成

| ファイル | 内容 | 件数(Unity のテストケース) |
|---|---|---|
| `test/host/kvm_api/test_kvm_api_parse.c` | ボディの解析の表(正常、境界 0/1/4/5、ほかのキー、重複、エスケープしたキー、文字列、小数、指数、負数、先頭ゼロ、巨大な数、余計な文字、NUL、64/65 バイト、全接頭辞、1 バイト置換) | 17 |
| `test/host/kvm_api/test_kvm_api_format.c` | 状態 JSON(7.1 の例と完全一致、`pc_led` の null・配列・最長の JSON、unknown、全列挙値、最長の JSON、バッファの全境界、範囲外の列挙値) | 19 |
| `test/host/kvm_api/test_kvm_api_handle.c` | モック backend: 全結果コードの対応、Retry-After(切り上げ、最小 1、0〜5001 ms の全値)、lock/unlock の対応、サービス未起動の 4 通り、判定の順序、想定外の結果 | 32 |
| `test/host/kvm_api/test_kvm_api_integration.c` | 実際の `kvm_ctrl` + モック HAL: select -> 受理 -> 完了 -> status、power の mismatch は何も出さない、busy / cooldown / unknown / atx_locked / 追従、フォールト後は 503、未起動 | 15 |
| `test/host/kvm_api/test_kvm_api_gate.c` | 未認証・Origin なし・JSON でないリクエストが backend に届かないこと(`decide` -> `handle` の手順を全入力で) | 2 |
| `test/host/kvm_api/test_kvm_api_fuzz.c` | 固定シード、ASan/UBSan。(1) パーサーを POSIX 正規表現のオラクルと 30 万回突き合わせ (2) ランダムな backend・本文・エンドポイントで応答の不変条件 20 万回 (3) 実 `kvm_ctrl` + モック HAL へのランダムな API 列(60 回 x 4000 ステップ): 電源操作の受理は常に「その時点の現在チャンネル」、拒否は何も始めない、モックの違反フラグが立たない | 3 |
| `test/host/kvm_api/test_kvm_api_ws_event.c` | `kvm_api_encode_ws_event`(`/ws` の `0x83` KVM_STATE、12 バイト。`WEB_API.md` §6、Issue #195)。下の「3. `0x83` KVM_STATE のエンコーダのテスト」 | 30 |
| `test/host/http_guard/test_decide_kvm.c` | `http_guard_decide` の KVM パス: 状態 x メソッド x パス x 4 つの真偽値の全 288 通り(独立に書いた期待値)、順序(Host -> セットアップ -> セッション -> メソッド -> Origin -> JSON)、既存パスの不変 | 10 |
| `test/host/web_assets/test_web_headers.c`(既存に追記) | `web_headers_allow_for_uri` の KVM パス(405 の `Allow` ヘッダー) | 既存のテストの中 |

Issue #85 で追加した Unity のテストケースは合計 94 件(新しい ctest の実行ファイルは 7 つ)。既存を含む全 56 の ctest が通った。Issue #195 で `test_kvm_api_ws_event` の 30 件(ctest の実行ファイル 1 つ)を足した。

ホストで確かめられないこと: `web_server.c` のハンドラが、`http_guard_decide` -> ボディの読み取り -> `kvm_api_handle` の順序で書かれていること、`kvm_service`(タスク・ミューテックス)の動作。IDF のヘッダーをスタブにした `gcc -fsyntax-only` までは通した。実機・IDF でのビルドと動作の確認は、Antigravity の device-check で行う。

## 2. ミューテーションテスト

方法: `tools/test/mutate_kvm_api.py` が、`components/` と `test/` をスクラッチにコピーし、`kvm_api.c`、`kvm_api_ws_event.c`、`http_guard.c` のどれかの 1 か所を置換 -> 再ビルド -> 関連するテストを実行、を繰り返す(ミュータントの定義は `tools/test/kvm_api_mutants.py`)。実行するテストは、`kvm_api.c` のミュータントでは `test_kvm_api_*` の 6 つ、`kvm_api_ws_event.c` のミュータントでは `test_kvm_api_ws_event` だけ、`http_guard.c` のミュータントでは `test_decide`、`test_decide_kvm`、`test_kvm_api_gate`、`test_kvm_api_integration`。1 つでも失敗(アサーション、ASan/UBSan、クラッシュ、タイムアウト)すれば「殺した」。`http_guard.c` のミュータントは、KVM 追加分(`HTTP_GUARD_PATH_KVM_*`、`POWER` のブロック)だけ。

```
python3 tools/test/mutate_kvm_api.py <repo> <スクラッチ> tools/test/kvm_api_mutants.py <結果.json>
```

**結果**(実行した最終の 1 回。ミュータントを入れる前のベースラインは、どちらも全テスト成功):

| 対象 | 実行した数 | 殺した数 | 生き残った数 | ビルドエラー |
|---|---|---|---|---|
| `kvm_api.c` | 138 | 137 | 1 | 0 |
| `kvm_api_ws_event.c`(2026-12-04 追加。W01〜W88。W16 は欠番) | 87 | 84 | 3 | 0 |
| `http_guard.c`(KVM 追加分) | 18 | 18 | 0 | 0 |
| 合計 | 243 | 239 | 4 | 0 |

(生き残り 4 つはすべて同値。2.1 を参照。`kvm_api.c` と `http_guard.c` の行は Issue #85 の結果で、`kvm_api_ws_event.c` を足した全件の再実行でも同じだった。)

`kvm_api_ws_event.c` の経緯: 最初の全件の実行は 244 個で、5 個がビルドエラー(W12・W52・W76・W77 は `-Werror` の未使用の引数・関数、W16 は `memset` の 13 バイトを `-Wstringop-overflow` が拒否)、1 個(W71)は old 文字列がずれて未実行だった。ビルドエラーは殺したことにしない。W12・W52・W76・W77 は `(void)x;` を足して書き直し、W71 は old 文字列を直し、W16 は同じ「`out[12]` を書く」ことを見る W20 で足りるので削除して、**全体を最初から実行し直した**(上の表)。生き残りの W63・W64・W67 はテストで殺せない(同値)。

スクリプトの修正: `mutate_kvm_api.py` は、前回の実行のビルドディレクトリが残っていると、`copytree` が更新時刻を保つためにミュータント入りのオブジェクトを「新しい」と判定し、ベースラインが落ちた(同じ作業先を 2 回使ったときに発生)。実行のたびに `build` を作り直すようにした。

経緯(Issue #85): 最初の実行は 144 個(3 個はミュータントの old 文字列が一意でなく未実行)で、138 個を殺し、1 個が生き残り、5 個がビルドエラー(`-Werror` の未使用変数。ミュータントの書き方の問題)だった。ミュータントの書き方を直して(`(void)x;` を足す、old 文字列に前後を足して一意にする)、上の表のとおり**全体を最初から実行し直した**。テストの追加が必要になった生き残りはなかった。

### 2.1 同値のミュータント

| ID | 変更箇所 | 同値の理由 |
|---|---|---|
| K01 | parse: body_len == 0 accepted | `body_len == 0` の検査を外しても、空のボディでは `skip_ws` が進まず、次の `expect_char` が `*i < len` で偽になって -1 を返す。同じ結果になる冗長な防御 |
| W63 | ws: cooldown clamp threshold `>` -> `>=` | `cooldown_ms == 65535` のとき、頭打ちしてもしなくても 65535 になる(`0xFFFF` に切り捨てても同じ値)。出力は変わらない |
| W64 | ws: cooldown clamp threshold `0xFFFF` -> `0xFFFE` | 65535 は `> 0xFFFE` で頭打ち(= 65535)、65534 以下は頭打ちされず値のまま。どの入力でも出力は同じ |
| W67 | ws: cooldown low byte `& 0xFFu` を外す | 外側の `(uint8_t)` のキャストが、同じく下位 8 ビットに切り詰める。`& 0xFFu` は冗長(読みやすさのために残している) |

### 2.2 殺したミュータントの一覧

「殺したテスト」は、失敗したテストのうち先頭の 2 つ(クラッシュは `<実行ファイル>:crash/rc=N`)。

| ID | 変更箇所 | 殺したテスト |
|---|---|---|
| K02 | parse: length limit 64 -> 65 | `test_length_limit_64`, `test_body_over_64_bytes_is_400` |
| K03 | parse: length limit 64 -> 63 (>=) | `test_length_limit_64`, `test_body_over_64_bytes_is_400` |
| K04 | parse: length limit removed | `test_length_limit_64`, `test_body_over_64_bytes_is_400` |
| K05 | parse: NULL channel out pointer not checked | `test_kvm_api_parse:crash/rc=1` |
| K06 | parse: NULL body not checked | `test_kvm_api_parse:crash/rc=1`, `test_kvm_api_handle:crash/rc=1` |
| K07 | parse: leading whitespace not skipped | `test_valid_with_json_whitespace`, `test_length_limit_64` |
| K08 | parse: '{' not required (any char) | `test_kvm_api_parse:crash/rc=1`, `test_kvm_api_fuzz:crash/rc=1` |
| K09 | parse: whitespace after '{' not skipped | `test_valid_with_json_whitespace`, `test_every_proper_prefix_is_rejected` |
| K10 | parse: key length check removed (over-read) | `test_kvm_api_parse:crash/rc=1`, `test_kvm_api_handle:crash/rc=1` |
| K11 | parse: key compare only first 8 chars | `test_single_byte_substitutions`, `test_parser_matches_independent_oracle` |
| K12 | parse: key compare ignores the memcmp result | `test_missing_or_other_keys`, `test_structure_errors` |
| K13 | parse: whitespace after key not skipped | `test_valid_with_json_whitespace`, `test_every_proper_prefix_is_rejected` |
| K14 | parse: ':' not required | `test_structure_errors`, `test_single_byte_substitutions` |
| K15 | parse: whitespace after ':' not skipped | `test_valid_with_json_whitespace`, `test_every_proper_prefix_is_rejected` |
| K16 | parse: value lower bound '1' -> '0' | `test_range_boundaries`, `test_single_byte_substitutions` |
| K17 | parse: value upper bound '4' -> '5' | `test_range_boundaries`, `test_single_byte_substitutions` |
| K18 | parse: value upper bound '4' -> '3' | `test_valid_channels`, `test_valid_with_json_whitespace` |
| K19 | parse: value lower bound '1' -> '2' | `test_valid_channels`, `test_valid_with_json_whitespace` |
| K20 | parse: value index check removed (over-read) | `test_kvm_api_parse:crash/rc=1`, `test_kvm_api_fuzz:crash/rc=1` |
| K21 | parse: value off by one (body[i] - '0' + 1) | `test_valid_channels`, `test_valid_with_json_whitespace` |
| K22 | parse: whitespace after value not skipped | `test_valid_with_json_whitespace`, `test_every_proper_prefix_is_rejected` |
| K23 | parse: '}' not required | `test_structure_errors`, `test_every_proper_prefix_is_rejected` |
| K24 | parse: trailing whitespace not skipped | `test_valid_with_json_whitespace`, `test_length_limit_64` |
| K25 | parse: trailing garbage allowed | `test_structure_errors`, `test_extra_characters_after_object` |
| K26 | parse: *channel written even on failure path (early) | `test_range_boundaries`, `test_missing_or_other_keys` |
| K27 | parse: vertical tab accepted as whitespace | `test_non_json_whitespace_is_rejected`, `test_parser_matches_independent_oracle` |
| K28 | parse: '\r' not whitespace | `test_valid_with_json_whitespace`, `test_parser_matches_independent_oracle` |
| K29 | parse: '\t' not whitespace | `test_valid_with_json_whitespace`, `test_parser_matches_independent_oracle` |
| K30 | parse: '\n' not whitespace | `test_valid_with_json_whitespace`, `test_parser_matches_independent_oracle` |
| K31 | parse: ' ' not whitespace | `test_valid_with_json_whitespace`, `test_length_limit_64` |
| K32 | parse: NUL treated as whitespace | `test_nul_bytes_are_rejected`, `test_parser_matches_independent_oracle` |
| K33 | parse: skip_ws ignores length (over-read) | `test_kvm_api_parse:crash/rc=1`, `test_body_over_64_bytes_is_400` |
| K34 | expect_char: length check removed (over-read) | `test_kvm_api_parse:crash/rc=1`, `test_kvm_api_fuzz:crash/rc=1` |
| K35 | status: state name idle -> busy | `test_doc_example_exact`, `test_state_names` |
| K36 | status: state name tracking -> switching | `test_state_names`, `test_tracking_manual_switch_is_busy` |
| K37 | status: state name atx -> power | `test_state_names`, `test_power_flow_busy_cooldown_and_retry_after` |
| K38 | status: invalid state accepted | `test_invalid_enum_values_fail`, `test_status_unexpected_failures_are_500` |
| K39 | status: sync name no_signal -> nosignal | `test_video_sync_names` |
| K40 | status: invalid sync accepted | `test_invalid_enum_values_fail` |
| K41 | status: op kind power_reset -> power_force | `test_last_op_all_kinds_and_results` |
| K42 | status: op result aborted -> completed | `test_last_op_all_kinds_and_results`, `test_fault_during_a_pulse_aborts_the_op_and_is_reported` |
| K43 | status: invalid op kind accepted | `test_invalid_enum_values_fail` |
| K44 | status: invalid op result accepted | `test_invalid_enum_values_fail` |
| K45 | status: active_channel not null for unknown | `test_unknown_state_hides_a_stale_channel` |
| K46 | status: active_channel lower bound removed | `test_active_channel_out_of_range_is_null` |
| K47 | status: active_channel upper bound 4 -> 5 | `test_active_channel_out_of_range_is_null` |
| K48 | status: atx_locked and atx_anomaly swapped | `test_unknown_state_has_null_channel_and_no_last_op`, `test_flags_are_independent` |
| K49 | status: fault always false | `test_flags_are_independent`, `test_status_with_fault_is_still_200` |
| K50 | status: cooldown_ms not reported | `test_cooldown_ms_values`, `test_status_ok` |
| K51 | status: last_op shown even if absent | `test_unknown_state_has_null_channel_and_no_last_op`, `test_last_op_hidden_when_has_last_op_false` |
| K52 | status: last_op channel reports op_id | `test_doc_example_exact`, `test_last_op_all_kinds_and_results` |
| K53 | status: NULL status not rejected | `test_kvm_api_format:crash/rc=1` |
| K54 | status: writer overflow not reported (>= -> >) | `test_kvm_api_format:crash/rc=1` |
| K55 | status: failure leaves partial output | `test_kvm_api_format:crash/rc=1` |
| K56 | status: out_len not zeroed on failure | `test_kvm_api_format:crash/rc=1` |
| K57 | status: u32 digit order reversed | `test_cooldown_ms_values`, `test_last_op_all_kinds_and_results` |
| K58 | status: u32 zero printed as empty | `test_doc_example_exact`, `test_unknown_state_has_null_channel_and_no_last_op` |
| K59 | status: w_init ok even with cap 0 | `test_kvm_api_format:crash/rc=1` |
| K60 | map: select accepted status 202 -> 200 | `test_select_accepted`, `test_select_op_id_is_passed_through` |
| K61 | map: power accepted omits action | `test_power_accepted_each_action`, `test_power_flow_busy_cooldown_and_retry_after` |
| K62 | map: power action name from wrong endpoint (reset -> press) | `test_power_accepted_each_action`, `test_power_flow_busy_cooldown_and_retry_after` |
| K63 | map: force endpoint passes press | `test_power_accepted_each_action`, `test_each_power_action_pulses_its_own_line_only_for_the_active_channel` |
| K64 | map: press endpoint passes reset | `test_power_accepted_each_action`, `test_power_flow_busy_cooldown_and_retry_after` |
| K65 | map: action name press -> power | `test_power_accepted_each_action`, `test_power_flow_busy_cooldown_and_retry_after` |
| K66 | map: op_id omitted from accepted body | `test_select_accepted`, `test_select_op_id_is_passed_through` |
| K67 | map: accepted channel reports 0 | `test_select_accepted`, `test_select_op_id_is_passed_through` |
| K68 | map: already_selected status 200 -> 202 | `test_select_already_selected_is_200`, `test_select_flow_to_completion_is_reflected_in_status` |
| K69 | map: already_selected for power not an error | `test_unexpected_results_are_500` |
| K70 | map: invalid_param -> 409 | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K71 | map: busy -> 429 | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K72 | map: busy code renamed | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K73 | map: unknown_state -> 400 | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K74 | map: channel_mismatch status 409 -> 400 | `test_channel_mismatch_reports_active_channel`, `test_channel_mismatch_with_unusable_active_channel_is_null` |
| K75 | map: channel_mismatch reports requested channel, not active | `test_channel_mismatch_reports_active_channel`, `test_channel_mismatch_with_unusable_active_channel_is_null` |
| K76 | map: mismatch active 1..4 check lower bound removed | `test_channel_mismatch_with_unusable_active_channel_is_null` |
| K77 | map: mismatch active upper bound 5 | `test_channel_mismatch_with_unusable_active_channel_is_null` |
| K78 | map: atx_locked -> 503 | `test_power_error_mapping_each_action`, `test_atx_locked_is_409` |
| K79 | map: cooldown -> 409 | `test_cooldown_retry_after_rounds_up_with_minimum_1`, `test_cooldown_with_unreadable_status_still_has_retry_after_1` |
| K80 | map: cooldown without Retry-After | `test_cooldown_retry_after_rounds_up_with_minimum_1`, `test_cooldown_with_unreadable_status_still_has_retry_after_1` |
| K81 | map: Retry-After rounds down | `test_cooldown_retry_after_rounds_up_with_minimum_1`, `test_cooldown_retry_after_for_every_ms_up_to_5_seconds` |
| K82 | map: Retry-After rounds to nearest | `test_cooldown_retry_after_rounds_up_with_minimum_1`, `test_cooldown_retry_after_for_every_ms_up_to_5_seconds` |
| K83 | map: Retry-After +1000 (exact multiples bumped) | `test_cooldown_retry_after_rounds_up_with_minimum_1`, `test_cooldown_retry_after_for_every_ms_up_to_5_seconds` |
| K84 | map: Retry-After minimum removed | `test_cooldown_retry_after_rounds_up_with_minimum_1`, `test_cooldown_retry_after_for_every_ms_up_to_5_seconds` |
| K85 | map: Retry-After computed in 32 bits (wraps) | `test_cooldown_retry_after_rounds_up_with_minimum_1` |
| K86 | map: Retry-After uses 0 instead of status cooldown | `test_cooldown_retry_after_rounds_up_with_minimum_1`, `test_cooldown_retry_after_for_every_ms_up_to_5_seconds` |
| K87 | map: status read only on mismatch (not cooldown) | `test_cooldown_retry_after_rounds_up_with_minimum_1`, `test_cooldown_retry_after_for_every_ms_up_to_5_seconds` |
| K88 | map: status read only on cooldown (not mismatch) | `test_channel_mismatch_reports_active_channel`, `test_channel_mismatch_status_is_read_under_the_same_lock` |
| K89 | map: status read after unlock (not under lock) | `test_channel_mismatch_reports_active_channel`, `test_channel_mismatch_status_is_read_under_the_same_lock` |
| K90 | map: status failure on mismatch used anyway | `test_channel_mismatch_with_unusable_active_channel_is_null`, `test_cooldown_with_unreadable_status_still_has_retry_after_1` |
| K91 | map: fault -> 500 | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K92 | map: fault code renamed | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K93 | map: kvm_ctrl NOT_READY mapped to internal error | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K94 | map: unexpected result treated as accepted | `test_unexpected_results_are_500`, `test_handle_invariants_with_random_backend` |
| K95 | map: not_ready -> 500 | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K96 | map: internal_error -> 503 | `test_unexpected_results_are_500`, `test_invalid_endpoint_is_500_and_touches_nothing` |
| K97 | handle: unlock not called after select/power | `test_select_accepted`, `test_select_already_selected_is_200` |
| K98 | handle: unlock skipped on mismatch/cooldown path (leak) | `test_channel_mismatch_reports_active_channel`, `test_channel_mismatch_status_is_read_under_the_same_lock` |
| K99 | handle: status unlock missing | `test_status_ok`, `test_status_not_ready_cases` |
| K100 | handle: select endpoint calls power | `test_select_accepted`, `test_select_already_selected_is_200` |
| K101 | handle: power endpoint calls select | `test_power_accepted_each_action`, `test_power_error_mapping_each_action` |
| K102 | handle: backend gets a different channel | `test_select_accepted`, `test_select_flow_to_completion_is_reflected_in_status` |
| K103 | handle: not_ready checked before the form (400 hidden) | `test_invalid_body_is_400_and_does_not_reach_the_backend`, `test_not_ready_cases_for_every_post_endpoint` |
| K104 | handle: invalid body does not set 400 status | `test_invalid_body_is_400_and_does_not_reach_the_backend`, `test_body_over_64_bytes_is_400` |
| K105 | handle: log_channel not recorded | `test_select_accepted`, `test_select_already_selected_is_200` |
| K106 | handle: lock failure ignored | `test_not_ready_cases_for_every_post_endpoint`, `test_handle_invariants_with_random_backend` |
| K107 | handle: status lock failure ignored | `test_status_not_ready_cases`, `test_handle_invariants_with_random_backend` |
| K108 | handle: ready() not consulted | `test_not_ready_cases_for_every_post_endpoint`, `test_not_ready_beats_every_kvm_ctrl_result_by_construction` |
| K109 | handle: ready function pointer not checked | `test_kvm_api_handle:crash/rc=1` |
| K110 | handle: lock function pointer not checked | `test_kvm_api_handle:crash/rc=1` |
| K111 | handle: unlock function pointer not checked | `test_kvm_api_handle:crash/rc=1` |
| K112 | handle: get_status function pointer not checked | `test_backend_with_missing_function_is_not_ready` |
| K113 | handle: select function pointer not checked | `test_backend_with_missing_function_is_not_ready` |
| K114 | handle: power function pointer not checked | `test_kvm_api_handle:crash/rc=1` |
| K115 | handle: NULL backend not checked | `test_kvm_api_handle:crash/rc=1`, `test_kvm_api_fuzz:crash/rc=1` |
| K116 | handle: status endpoint logs on success | `test_status_ok`, `test_status_after_boot` |
| K117 | handle: status NOT_READY mapped to 500 | `test_status_not_ready_cases`, `test_kvm_ctrl_not_initialized_is_503_not_ready` |
| K118 | handle: status accepts non-OK result | `test_status_unexpected_failures_are_500` |
| K119 | handle: status format failure ignored | `test_status_ok`, `test_status_with_fault_is_still_200` |
| K120 | handle: status body_len not set | `test_status_ok`, `test_handle_invariants_with_random_backend` |
| K121 | handle: invalid endpoint falls through to power | `test_invalid_endpoint_is_500_and_touches_nothing`, `test_handle_invariants_with_random_backend` |
| K122 | handle: NULL response not checked | `test_kvm_api_handle:crash/rc=1` |
| K123 | handle: POST not logged | `test_select_accepted`, `test_select_already_selected_is_200` |
| K124 | handle: endpoint kind select -> power_press | `test_select_accepted`, `test_select_already_selected_is_200` |
| K125 | handle: endpoint kind power_force -> power_reset | `test_power_accepted_each_action`, `test_power_error_mapping_each_action` |
| K126 | handle: response not zeroed | `test_kvm_api_handle:crash/rc=1`, `test_kvm_api_fuzz:crash/rc=1` |
| K127 | handle: set_error body_len not set | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K128 | handle: set_error log_reason not set | `test_select_error_mapping`, `test_power_error_mapping_each_action` |
| K129 | handle: status endpoint dispatched as POST | `test_body_is_ignored_for_status`, `test_backend_with_missing_function_is_not_ready` |
| K130 | status: pc_led is always null | `test_pc_led_enabled_exact`, `test_doc_example_with_pc_led_exact` |
| K131 | status: pc_led is never null (disabled still prints the array) | `test_doc_example_exact`, `test_unknown_state_has_null_channel_and_no_last_op`, `test_last_op_all_kinds_and_results`, `test_last_op_hidden_when_has_last_op_false`, `test_pc_led_disabled_is_null_even_if_values_are_set`, `test_status_ok` |
| K132 | status: pc_led channel numbers start at 0 | `test_pc_led_enabled_exact`, `test_doc_example_with_pc_led_exact` |
| K133 | status: pc_led valid flag ignored (unread channel printed as a value) | `test_pc_led_enabled_exact`, `test_doc_example_with_pc_led_exact` |
| K134 | status: pc_led pwr printed from hdd | `test_pc_led_enabled_exact`, `test_doc_example_with_pc_led_exact` |
| K135 | status: pc_led hdd printed from pwr | `test_pc_led_enabled_exact`, `test_doc_example_with_pc_led_exact` |
| K136 | status: pc_led age_ms printed as 0 | `test_pc_led_enabled_exact`, `test_doc_example_with_pc_led_exact` |
| K137 | status: pc_led array has no separators | `test_pc_led_enabled_exact`, `test_doc_example_with_pc_led_exact` |
| K138 | status: pc_led printed only for 3 channels | `test_pc_led_enabled_exact`, `test_doc_example_with_pc_led_exact` |
| W01 | ws: type byte 0x83 -> 0x84 | `test_every_byte_position`, `test_all_zero_idle_status` |
| W02 | ws: pwr bit 0 -> 1 | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W03 | ws: hdd bit 1 -> 0 | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W04 | ws: pc_led_valid bit 2 -> 3 | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W05 | ws: atx_locked bit 3 -> 4 | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W06 | ws: atx_anomaly bit 4 -> 5 | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W07 | ws: fault bit 5 -> 6 | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W08 | ws: ready bit 6 -> 7 | `test_every_byte_position`, `test_all_zero_idle_status` |
| W09 | ws: ready bit not set when ready | `test_every_byte_position`, `test_all_zero_idle_status` |
| W10 | ws: ready false still encodes st (\|\| -> &&) | `test_kvm_api_ws_event:crash/rc=1` |
| W11 | ws: NULL st not checked (ready true) | `test_kvm_api_ws_event:crash/rc=1` |
| W12 | ws: ready argument ignored (only NULL st is treated as not ready) | `test_not_ready_ignores_status_completely`, `test_ready_bit_follows_the_argument_only` |
| W13 | ws: NULL out not checked | `test_kvm_api_ws_event:crash/rc=1` |
| W14 | ws: NULL out returns 12 | `test_null_out_returns_zero_and_writes_nothing` |
| W15 | ws: output not zeroed first | `test_all_zero_idle_status`, `test_unknown_state_forces_channel_zero_and_no_led` |
| W17 | ws: zeroing 11 bytes (out[11] left) | `test_all_zero_idle_status`, `test_unknown_state_forces_channel_zero_and_no_led` |
| W18 | ws: not-ready returns 0 | `test_not_ready_ignores_status_completely`, `test_not_ready_with_null_status` |
| W19 | ws: final return 11 | `test_every_byte_position`, `test_all_zero_idle_status` |
| W20 | ws: writes out[12] (past the end) | `test_every_byte_position`, `test_all_zero_idle_status` |
| W21 | ws: writes out[-1] (before the start) | `test_every_byte_position`, `test_all_zero_idle_status` |
| W22 | ws: channel lower bound >= 1 -> > 1 | `test_all_zero_idle_status`, `test_active_channel_range` |
| W23 | ws: channel upper bound <= 4 -> < 4 | `test_active_channel_range`, `test_pc_led_uses_only_the_active_channel` |
| W24 | ws: channel upper bound <= 4 -> <= 5 | `test_kvm_api_ws_event:crash/rc=1` |
| W25 | ws: unknown state does not force channel 0 | `test_unknown_state_forces_channel_zero_and_no_led`, `test_consistent_with_status_json_structured` |
| W26 | ws: unknown check inverted | `test_every_byte_position`, `test_all_zero_idle_status` |
| W27 | ws: out[2] from raw active_channel (not range-checked) | `test_active_channel_range`, `test_unknown_state_forces_channel_zero_and_no_led` |
| W28 | ws: pc_led enabled flag ignored | `test_pc_led_valid_requires_enabled`, `test_consistent_with_status_json_structured` |
| W29 | ws: pc_led channel 0 not excluded | `test_kvm_api_ws_event:crash/rc=1` |
| W30 | ws: pc_led index ch instead of ch-1 | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W31 | ws: pc_led always channel 1 | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W32 | ws: pc_led valid flag ignored | `test_pc_led_valid_requires_valid_flag_and_zeros_pwr_hdd`, `test_pc_led_uses_only_the_active_channel` |
| W33 | ws: stale limit <= -> < | `test_pc_led_age_boundary`, `test_consistent_with_status_json_structured` |
| W34 | ws: stale limit 500 -> 501 | `test_pc_led_age_boundary`, `test_pc_led_uses_only_the_active_channel` |
| W35 | ws: stale limit 500 -> 499 | `test_pc_led_age_boundary`, `test_consistent_with_status_json_structured` |
| W36 | ws: age condition removed | `test_pc_led_age_boundary`, `test_pc_led_uses_only_the_active_channel` |
| W37 | ws: age condition inverted | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W38 | ws: age compared with \|\| (valid or fresh) | `test_pc_led_valid_requires_valid_flag_and_zeros_pwr_hdd`, `test_pc_led_age_boundary` |
| W39 | ws: pc_led_valid bit never set | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W40 | ws: pwr / hdd set even when not valid | `test_pc_led_valid_requires_valid_flag_and_zeros_pwr_hdd`, `test_pc_led_age_boundary` |
| W41 | ws: pwr taken from hdd | `test_each_flag_bit_is_independent`, `test_pc_led_uses_only_the_active_channel` |
| W42 | ws: hdd taken from pwr | `test_each_flag_bit_is_independent`, `test_pc_led_uses_only_the_active_channel` |
| W43 | ws: pwr never set | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W44 | ws: hdd never set | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W45 | ws: pwr inverted | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W46 | ws: atx_locked never set | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W47 | ws: atx_anomaly never set | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W48 | ws: fault never set | `test_every_byte_position`, `test_each_flag_bit_is_independent` |
| W49 | ws: atx_locked taken from atx_anomaly | `test_each_flag_bit_is_independent`, `test_consistent_with_status_json_structured` |
| W50 | ws: atx_anomaly taken from fault | `test_each_flag_bit_is_independent`, `test_consistent_with_status_json_structured` |
| W51 | ws: fault taken from atx_locked | `test_each_flag_bit_is_independent`, `test_consistent_with_status_json_structured` |
| W52 | ws: state raw value instead of the table | `test_state_out_of_range_is_zero` |
| W53 | ws: state unknown -> 1 | `test_state_mapping_all_values`, `test_unknown_state_forces_channel_zero_and_no_led` |
| W54 | ws: state idle -> 2 | `test_all_zero_idle_status`, `test_state_mapping_all_values` |
| W55 | ws: state switching -> 3 | `test_state_mapping_all_values`, `test_consistent_with_status_json_structured` |
| W56 | ws: state tracking -> 2 | `test_state_mapping_all_values`, `test_consistent_with_status_json_structured` |
| W57 | ws: state atx -> 3 | `test_every_byte_position`, `test_state_mapping_all_values` |
| W58 | ws: state out of range -> 1 | `test_state_out_of_range_is_zero` |
| W59 | ws: cooldown clamp value 0xFFFF -> 0xFFFE | `test_cooldown_clamp`, `test_consistent_with_status_json_random` |
| W60 | ws: cooldown clamp threshold 0xFFFF -> 0x1FFFF | `test_cooldown_clamp`, `test_consistent_with_status_json_random` |
| W61 | ws: cooldown not clamped (truncated) | `test_cooldown_clamp`, `test_consistent_with_status_json_random` |
| W62 | ws: cooldown clamp threshold 0xFFFF -> 0x7FFF | `test_cooldown_clamp`, `test_consistent_with_status_json_random` |
| W65 | ws: cooldown bytes swapped | `test_every_byte_position`, `test_cooldown_clamp` |
| W66 | ws: cooldown high byte shift 8 -> 7 | `test_every_byte_position`, `test_cooldown_clamp` |
| W68 | ws: last_op id byte 1 shift 8 -> 7 | `test_every_byte_position`, `test_last_op_id_is_little_endian_u32` |
| W69 | ws: last_op id byte 2 shift 16 -> 15 | `test_every_byte_position`, `test_last_op_id_is_little_endian_u32` |
| W70 | ws: last_op id byte 3 shift 24 -> 23 | `test_every_byte_position`, `test_last_op_id_is_little_endian_u32` |
| W71 | ws: last_op id big endian | `test_every_byte_position`, `test_last_op_all_kinds_and_results` |
| W72 | ws: last_op id byte 0 omitted | `test_every_byte_position`, `test_last_op_all_kinds_and_results` |
| W73 | ws: last_op always encoded (has_last_op ignored) | `test_all_zero_idle_status`, `test_unknown_state_forces_channel_zero_and_no_led` |
| W74 | ws: last_op encoded only when has_last_op is false | `test_every_byte_position`, `test_all_zero_idle_status` |
| W75 | ws: last_op kind and result swapped | `test_last_op_all_kinds_and_results`, `test_consistent_with_status_json_random` |
| W76 | ws: last_op result never written | `test_every_byte_position`, `test_last_op_all_kinds_and_results` |
| W77 | ws: last_op kind never written | `test_every_byte_position`, `test_last_op_all_kinds_and_results` |
| W78 | ws: op kind select -> 0 | `test_last_op_all_kinds_and_results`, `test_consistent_with_status_json_random` |
| W79 | ws: op kind power_press -> 3 | `test_last_op_all_kinds_and_results`, `test_consistent_with_status_json_random` |
| W80 | ws: op kind power_reset -> 2 | `test_every_byte_position`, `test_last_op_all_kinds_and_results` |
| W81 | ws: op kind power_force -> 3 | `test_last_op_all_kinds_and_results`, `test_consistent_with_status_json_random` |
| W82 | ws: op kind out of range -> 1 | `test_last_op_out_of_range_enums_are_zero` |
| W83 | ws: op result pending -> 0 | `test_last_op_all_kinds_and_results`, `test_consistent_with_status_json_random` |
| W84 | ws: op result completed -> 3 | `test_last_op_all_kinds_and_results`, `test_consistent_with_status_json_random` |
| W85 | ws: op result aborted -> 2 | `test_every_byte_position`, `test_last_op_all_kinds_and_results` |
| W86 | ws: op result out of range -> 1 | `test_last_op_out_of_range_enums_are_zero` |
| W87 | ws: out[2] / out[1] swapped | `test_every_byte_position`, `test_state_mapping_all_values` |
| W88 | ws: flags written to out[2] | `test_every_byte_position`, `test_all_zero_idle_status` |
| G01 | guard: status allows POST | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G02 | guard: status requires POST instead of GET | `test_exhaustive_kvm_paths`, `test_allow_requires_everything` |
| G03 | guard: status always allowed (method ignored) | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G04 | guard: status requires Origin | `test_exhaustive_kvm_paths`, `test_allow_requires_everything` |
| G05 | guard: select/power allow GET | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G06 | guard: select/power method check removed | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G07 | guard: select/power Origin not required | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G08 | guard: select/power JSON not required | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G09 | guard: JSON checked before Origin | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G10 | guard: Origin checked before method | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G11 | guard: power path not covered (falls to generic POST) | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G12 | guard: select path not covered (falls to generic POST) | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G13 | guard: status path not covered (falls to generic) | `test_exhaustive_kvm_paths`, `test_check_order_session_method_origin_json` |
| G14 | guard: KVM block placed before the session check (no 401) | `test_exhaustive_kvm_paths`, `test_unauthenticated_is_401_on_every_kvm_path_and_method` |
| G15 | guard: power path ignores the session | `test_exhaustive_kvm_paths`, `test_unauthenticated_is_401_on_every_kvm_path_and_method` |
| G16 | guard: status ignores the session | `test_exhaustive_kvm_paths`, `test_unauthenticated_is_401_on_every_kvm_path_and_method` |
| G17 | guard: NEEDS_SETUP lets the KVM paths through | `test_exhaustive_kvm_paths`, `test_needs_setup_blocks_every_kvm_path` |
| G18 | guard: select allowed without session check in NEEDS_SETUP | `test_exhaustive_kvm_paths`, `test_needs_setup_blocks_every_kvm_path` |

## 3. `0x83` KVM_STATE のエンコーダのテスト(`test_kvm_api_ws_event.c`、Issue #195)

対象は `size_t kvm_api_encode_ws_event(const kvm_ctrl_status_t *st, bool ready, uint8_t out[KVM_API_WS_EVENT_LEN])`(`components/kvm_api/kvm_api_ws_event.c`、純 C)。レイアウトの正は `docs/WEB_API.md` §6。**期待値は WEB_API.md の表から手で書いたバイト列**で、実装の対応表を使い回さない。`out` はガード領域の中に置き(前 24 バイト、後ろ 28 バイトを `0xA5` で埋める)、12 バイトの前後が変わらないことを毎回確かめる(12 バイトの中は `0xEE` で埋め、書かれないバイトが残らないことも見る)。

| 観点 | テスト |
|---|---|
| 全バイトの位置・既定値 | `test_every_byte_position`(全部の値を違う値にして、12 バイト完全一致)、`test_all_zero_idle_status`、`test_length_constants`(`LEN` = 12、`STALE_MS` = 500) |
| `flags` の各ビットが独立に効く | `test_each_flag_bit_is_independent`(pwr / hdd / atx_locked / atx_anomaly / fault をそれぞれ単独で、全部立てても bit7 は 0)、`test_flags_do_not_change_other_bytes` |
| `state` の対応 | `test_state_mapping_all_values`(unknown〜atx の 5 値と、enum の数値)、`test_state_out_of_range_is_zero` |
| `active_channel` | `test_active_channel_range`(0〜255 のすべて: 1..4 のときだけそのまま)、`test_unknown_state_forces_channel_zero_and_no_led`(state が unknown のときは 0) |
| `pc_led_valid` の全条件 | `test_pc_led_valid_requires_enabled`、`..._requires_active_channel_1_to_4`(0、5、255)、`..._requires_valid_flag_and_zeros_pwr_hdd`、`test_pc_led_age_boundary`(0、1、499、500(含む)、501、UINT32_MAX など)、`test_pc_led_uses_only_the_active_channel`(ほかのチャンネルに逆の値・古い値・読めていない値を入れて、混ざらない) |
| `cooldown_ms` | `test_cooldown_clamp`(0、1、255、256、65534、65535、65536、65537、UINT32_MAX。リトルエンディアン) |
| `last_op` | `test_last_op_all_kinds_and_results`(4 種 x 3 結果)、`test_last_op_id_is_little_endian_u32`、`test_no_last_op_zeroes_bytes_6_to_11`(`has_last_op` が false なら、残った値は出さない)、`test_last_op_out_of_range_enums_are_zero` |
| `ready` と NULL | `test_not_ready_ignores_status_completely`(ready = false なら、`st` の中身は一切見ない。`type` 以外は 0)、`test_not_ready_with_null_status`、`test_ready_true_with_null_status_is_the_same_as_not_ready`、`test_ready_bit_follows_the_argument_only`、`test_null_out_returns_zero_and_writes_nothing` |
| 戻り値・副作用・範囲 | `test_return_value_is_always_12_and_guard_is_kept`、`test_encoder_does_not_modify_status` |
| **`GET /api/v1/kvm/status` の JSON との整合** | `test_consistent_with_status_json_structured`(state x active_channel(0〜5)x pc_led_enabled x valid x age_ms(0/499/500/501/UINT32_MAX)x pwr/hdd/atx_locked/atx_anomaly/fault の全組み合わせ。別チャンネルは逆の値)、`test_consistent_with_status_json_random`(固定シード 4 万回)。同じ `kvm_ctrl_status_t` から `kvm_api_format_status` で JSON を作り、JSON から(エンコーダとは別の実装で)組み立てた 12 バイトと比べる: `state` の文字列の順、`active_channel`(null は 0)、`atx_locked` / `atx_anomaly` / `fault`、`cooldown_ms`(65535 で頭打ち)、`last_op`(null なら 0、`kind` / `result` の文字列の順)、`pc_led`(null なら valid = 0。配列なら、表示中のチャンネルの要素が値ありで `age_ms <= 500` のとき valid で、`pwr` / `hdd` はその値) |
| 実際の `kvm_ctrl` | `test_real_kvm_ctrl_status`(`kvm_ctrl` + モック HAL。`pc_led_poll_ms` を有効にして、4 チャンネルを読んだ後の `kvm_ctrl_get_status` から、期待のバイトと JSON との整合。select を要求して pending -> switching の `last_op` も確認)、`test_real_kvm_ctrl_without_pc_led_has_no_valid_bit` |

設計上の判断(契約の補足):
- **`state` が unknown のとき `active_channel` は 0、`pc_led_valid` も 0**。`kvm_ctrl` は unknown のとき `active_channel` を 0 にするので、実際には起きないが、矛盾した入力でも WEB_API.md §6 の表(「unknown のとき 0」)と状態 JSON(`active_channel: null`)に合わせる。
- 列挙値(`state`、`last_op.kind`、`last_op.result`)が範囲外のときは、対応するバイトを 0 にする(状態 JSON は範囲外でエラーにするが、エンコーダは 12 バイトを必ず返す)。
- `ready` が false、または `st` が NULL なら、`type`(`0x83`)以外はすべて 0(`flags` の bit6 も 0)。

変異体(`W01`〜`W88`、W16 は欠番。`tools/test/kvm_api_mutants.py`)の内訳: 比較演算子(チャンネルの `>= 1` / `<= 4`、鮮度の `<=` -> `<` / `> `/ +1 / -1 / 条件の除去 / `&&` -> `||`)、`flags` の各ビットの位置(W02〜W08)と、各フラグを別のフィールドから取る・立てない、シフト(`>> 8` / `>> 16` / `>> 24` の位置と、リトルエンディアン -> ビッグエンディアン)、頭打ち(値・しきい値・除去)、`state` / `kind` / `result` の対応表(各 1 値のずれと範囲外の既定値)、`ready` の扱い(ビット、`||` -> `&&`、引数の無視)、NULL の扱い(`st` と `out`)、`out` の範囲(`out[12]`、`out[-1]`、`memset` の長さ)、`has_last_op`。
