/*
 * kvm_ctrl_read_pc_led（docs/INTERFACES.md 6.6）: 引数、未対応、フォールト、IDLE でないときの BUSY（HAL を呼ばない）、
 * 成功、HAL の BUSY / -1 / ERR_ADDR の扱い、A0/A1 と board_addr が変わらないこと。
 *
 * 契約の要点: A0/A1 は ATX の 74HC139 と PC の LED の 74HC4052 で共通。kvm_logic が A0/A1 を設定してセットアップを待つ間
 * （IDLE でない間）に読むと、別のチャンネルの PC の電源を押しかねない。そこで kvm_ctrl は、IDLE でない、線が有効、
 * pending の操作がある、のいずれかなら HAL を呼ばずに BUSY を返す。
 */
#include "kc_common.h"

void setUp(void) { fx_reset(1); }
void tearDown(void) {}

static unsigned hal_reads(void) { return mock_calls(&M, MOCK_FN_READ_PC_LED); }

/* HAL を呼ばずに result で終わったこと（出力は false のまま、A0/A1 にも触れていない） */
static void expect_rejected_without_hal(kvm_ctrl_result_t want, uint8_t ch) {
    unsigned reads = hal_reads();
    unsigned changes = M.addr_changes;
    uint8_t addr = M.addr;
    uint8_t board_addr = C.board_addr;
    bool p = true, h = true;
    TEST_ASSERT_EQUAL(want, kvm_ctrl_read_pc_led(&C, ch, &p, &h));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(reads, hal_reads(), "HAL read_pc_led must not be called");
    TEST_ASSERT_EQUAL_UINT(changes, M.addr_changes);
    TEST_ASSERT_EQUAL_UINT8(addr, M.addr);
    TEST_ASSERT_EQUAL_UINT8(board_addr, C.board_addr);
    TEST_ASSERT_FALSE(p);
    TEST_ASSERT_FALSE(h);
    TEST_ASSERT_FALSE(mock_violated(&M));
}

/* ====================================================================================================
 * 引数・未対応・フォールト
 * ================================================================================================== */

void test_invalid_params(void) {
    fx_boot(2);
    bool p = true, h = true;
    /* ctrl が NULL: 出力は false にする */
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_INVALID_PARAM, kvm_ctrl_read_pc_led(NULL, 1, &p, &h));
    TEST_ASSERT_FALSE(p);
    TEST_ASSERT_FALSE(h);
    /* 出力先が NULL */
    p = true;
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_INVALID_PARAM, kvm_ctrl_read_pc_led(&C, 1, &p, NULL));
    TEST_ASSERT_FALSE(p);
    h = true;
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_INVALID_PARAM, kvm_ctrl_read_pc_led(&C, 1, NULL, &h));
    TEST_ASSERT_FALSE(h);
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_INVALID_PARAM, kvm_ctrl_read_pc_led(&C, 1, NULL, NULL));
    /* channel が 1..4 でない */
    const uint8_t bad[] = {0, 5, 6, 255};
    for (size_t i = 0; i < sizeof(bad); i++) expect_rejected_without_hal(KVM_CTRL_ERR_INVALID_PARAM, bad[i]);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
    TEST_ASSERT_FALSE(fx_status().fault);
    /* 境界の 1 と 4 は有効 */
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 4, &p, &h));
}

void test_not_ready_when_not_initialized(void) {
    kvm_ctrl_t raw;
    memset(&raw, 0, sizeof(raw));
    bool p = true, h = true;
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_NOT_READY, kvm_ctrl_read_pc_led(&raw, 1, &p, &h));
    TEST_ASSERT_FALSE(p);
    TEST_ASSERT_FALSE(h);
    /* 判定の順序: NOT_READY は、pwr・hdd・channel の検査より先（kvm_ctrl_select と同じ） */
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_NOT_READY, kvm_ctrl_read_pc_led(&raw, 0, &p, &h));
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_NOT_READY, kvm_ctrl_read_pc_led(&raw, 1, NULL, &h));
    /* init が引数の不備で失敗した ctrl も使えない */
    kvm_board_hal_t hal = mock_hal(&M);
    hal.set_addr = NULL;
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_INVALID_PARAM, kvm_ctrl_init(&C, &CFG, &hal));
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_NOT_READY, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
}

void test_not_supported_when_hal_has_no_read_pc_led(void) {
    fx_reset(1);
    mock_set_led_channel(&M, 2);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    kvm_board_hal_t hal = mock_hal(&M);
    hal.read_pc_led = NULL; /* 未配線は、init が受け付ける（省略可） */
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_init(&C, &CFG, &hal));
    fx_tick(0);
    fx_steps(6);
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, fx_status().state);
    mock_reset_calls(&M);

    expect_rejected_without_hal(KVM_CTRL_ERR_NOT_SUPPORTED, 3);
    TEST_ASSERT_FALSE(fx_status().fault); /* 未対応はフォールトではない */
    /* 引数の検査が先 */
    expect_rejected_without_hal(KVM_CTRL_ERR_INVALID_PARAM, 0);
    /* 切替・ATX は普通に動く */
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 1, NULL));
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_step());
}

void test_fault_latched_returns_fault_without_hal(void) {
    fx_boot(2);
    mock_fail_nth(&M, MOCK_FN_READ_LED, 1);
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, fx_step());
    TEST_ASSERT_TRUE(fx_status().fault);
    expect_rejected_without_hal(KVM_CTRL_ERR_FAULT, 1);
    /* 引数の不備は、フォールト中でも INVALID_PARAM */
    expect_rejected_without_hal(KVM_CTRL_ERR_INVALID_PARAM, 0);
    TEST_ASSERT_EQUAL(KVM_CTRL_FAULT_READ_LED, fx_status().fault_reason);
}

void test_not_supported_takes_priority_over_fault(void) {
    /* 判定の順序（kvm_ctrl.h）: 引数 -> NOT_READY -> NOT_SUPPORTED -> FAULT -> BUSY -> HAL */
    fx_reset(1);
    mock_set_led_channel(&M, 2);
    kvm_board_hal_t hal = mock_hal(&M);
    hal.read_pc_led = NULL;
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_init(&C, &CFG, &hal));
    mock_fail_nth(&M, MOCK_FN_READ_LED, 1);
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, fx_tick(0));
    expect_rejected_without_hal(KVM_CTRL_ERR_NOT_SUPPORTED, 1);
}

/* ====================================================================================================
 * 成功
 * ================================================================================================== */

void test_success_returns_values_and_restores_addr(void) {
    fx_boot(2);
    mock_set_pc_led(&M, 1, true, false);
    mock_set_pc_led(&M, 2, false, true);
    mock_set_pc_led(&M, 3, true, true);
    mock_set_pc_led(&M, 4, false, false);
    const bool exp_pwr[5] = {false, true, false, true, false};
    const bool exp_hdd[5] = {false, false, true, true, false};
    for (uint8_t ch = 1; ch <= 4; ch++) {
        unsigned reads = hal_reads();
        unsigned changes = M.addr_changes;
        bool p = !exp_pwr[ch], h = !exp_hdd[ch]; /* 逆の値で始めて、書き込まれることを確かめる */
        TEST_ASSERT_EQUAL_MESSAGE(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, ch, &p, &h), "read must succeed in IDLE");
        TEST_ASSERT_EQUAL_UINT(reads + 1, hal_reads());
        TEST_ASSERT_EQUAL_INT(exp_pwr[ch], p);
        TEST_ASSERT_EQUAL_INT(exp_hdd[ch], h);
        /* HAL への引数はチャンネル。A0/A1 は、読むために channel に変わり（2 以外）、元の 2 に戻っている */
        const mock_call_t *e = mock_log_at(&M, M.log_len - 1);
        TEST_ASSERT_NOT_NULL(e);
        TEST_ASSERT_EQUAL_INT(MOCK_FN_READ_PC_LED, e->fn);
        TEST_ASSERT_EQUAL_INT(ch, e->arg);
        TEST_ASSERT_EQUAL_INT(0, e->ret);
        /* 現在のアドレス（2）と同じチャンネルは、A0/A1 に触れない（INTERFACES.md 6.7） */
        TEST_ASSERT_EQUAL_UINT(changes + (ch == 2 ? 0u : 2u), M.addr_changes);
        TEST_ASSERT_EQUAL_UINT8(2, M.addr);
        TEST_ASSERT_EQUAL_UINT8(2, C.board_addr);
    }
    /* kvm_ctrl 自身は、A0/A1 を触らない・線を動かさない・フォールトにしない */
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_SET_ADDR));
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_ASSERT_LINE));
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_RELEASE_LINE));
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_RELEASE_ALL));
    TEST_ASSERT_EQUAL_STRING("", fx_trace());
    TEST_ASSERT_FALSE(fx_status().fault);
    TEST_ASSERT_FALSE(mock_violated(&M));
}

void test_read_does_not_disturb_later_switch(void) {
    /* 読んだあとの切替は、board_addr（読む前のまま = 2）との差分で set_addr(1) する */
    fx_boot(2);
    bool p, h;
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 3, &p, &h));
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 1, NULL));
    fx_complete_switch(1);
    TEST_ASSERT_EQUAL_STRING("a1@70 S3:250@80 r3@230", fx_trace());
    TEST_ASSERT_EQUAL_UINT8(1, M.addr);
    TEST_ASSERT_EQUAL_UINT8(1, C.board_addr);
    TEST_ASSERT_FALSE(mock_violated(&M));
    /* 切替が終わって IDLE に戻れば、また読める */
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 2, &p, &h));
    TEST_ASSERT_EQUAL_UINT8(1, M.addr);
}

/* ====================================================================================================
 * IDLE でない間は BUSY（HAL を呼ばない）
 * ================================================================================================== */

/* 今の kvm_logic の状態で読む。IDLE なら成功（HAL を 1 回）、そうでなければ BUSY（HAL を呼ばない）。見た状態のビットを返す */
static unsigned probe(void) {
    kvm_logic_state_t s = C.logic.state;
    if (s == KVM_STATE_IDLE) {
        unsigned reads = hal_reads();
        bool p = true, h = true;
        TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
        TEST_ASSERT_EQUAL_UINT(reads + 1, hal_reads());
    } else {
        expect_rejected_without_hal(KVM_CTRL_ERR_BUSY, 1 + (uint8_t)(s % 4));
        TEST_ASSERT_FALSE(fx_status().fault);
    }
    return 1u << s;
}

#define ALL_STATES ((1u << (KVM_STATE_ATX_PULSE + 1)) - 1u)

void test_busy_in_every_non_idle_state_and_hal_not_called(void) {
    unsigned seen = 0;

    /* 切替（LED が追従しない: タイムアウトで A0/A1 を戻す）: SETUP -> PULSE -> WAIT_LED -> REVERT_SETUP -> IDLE */
    fx_boot(2);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 1, NULL));
    seen |= probe(); /* 要求の直後、tick の前から SWITCH_WAIT_SETUP */
    for (int i = 0; i < 400; i++) {
        fx_step();
        seen |= probe();
    }
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, fx_status().state);

    /* 切替（LED が追従する。映像が来ない）: WAIT_VIDEO */
    fx_boot(2);
    mock_set_sync(&M, KVM_VIDEO_SYNC_UNKNOWN);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 3, NULL));
    for (int i = 0; i < 400; i++) {
        if (C.logic.state == KVM_STATE_SWITCH_WAIT_LED) mock_set_led_channel(&M, 3);
        fx_step();
        seen |= probe();
    }

    /* 手動切替への追従: MANUAL_TRACK_WAIT_LED / WAIT_VIDEO */
    fx_boot(1);
    mock_set_sync(&M, KVM_VIDEO_SYNC_UNKNOWN);
    mock_set_led_channel(&M, 3);
    for (int i = 0; i < 400; i++) {
        fx_step();
        seen |= probe();
    }

    /* UNKNOWN: 起動直後（tick 前）と、LED が消えたとき */
    fx_reset(1);
    mock_set_led_channel(&M, 2);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    seen |= probe();
    fx_boot(2);
    mock_set_led_off(&M);
    for (int i = 0; i < 10; i++) {
        fx_step();
        seen |= probe();
    }

    /* ATX（3 種類）: WAIT_SETUP -> PULSE */
    const kvm_ctrl_power_action_t actions[] = {KVM_CTRL_POWER_PRESS, KVM_CTRL_POWER_RESET, KVM_CTRL_POWER_FORCE};
    for (size_t a = 0; a < sizeof(actions) / sizeof(actions[0]); a++) {
        fx_boot(2);
        TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_power(&C, 2, actions[a], NULL));
        seen |= probe();
        for (int i = 0; i < 600; i++) {
            fx_step();
            seen |= probe();
        }
    }
    TEST_ASSERT_EQUAL_HEX_MESSAGE(ALL_STATES, seen, "every kvm_logic state must have been probed");
}

/* 各状態の BUSY は、pending の操作や有効な線に頼らない（それらは冗長な防御）。kvm_logic の状態だけを IDLE 以外にして確かめる */
void test_busy_for_every_non_idle_logic_state_without_pending_op_or_line(void) {
    for (int st = KVM_STATE_UNKNOWN; st <= KVM_STATE_ATX_PULSE; st++) {
        if (st == KVM_STATE_IDLE) continue;
        fx_boot(2);
        TEST_ASSERT_FALSE(fx_status().has_last_op);
        TEST_ASSERT_EQUAL_INT(KVM_BOARD_LINE_COUNT, C.asserted);
        C.logic.state = (kvm_logic_state_t)st;
        expect_rejected_without_hal(KVM_CTRL_ERR_BUSY, 3);
        TEST_ASSERT_FALSE(fx_status().fault);
        C.logic.state = KVM_STATE_IDLE; /* IDLE に戻せば読める */
        bool p, h;
        TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 3, &p, &h));
    }
}

void test_busy_when_a_line_is_asserted_even_if_idle(void) {
    /* 防御: 線が有効（asserted）なら、kvm_logic が IDLE でも読まない。通常は到達しないので、内部状態を直接作る */
    const kvm_board_line_t lines[] = {KVM_BOARD_LINE_POWER, KVM_BOARD_LINE_POWER_FORCE, KVM_BOARD_LINE_RESET,
                                      KVM_BOARD_LINE_KVM_1, KVM_BOARD_LINE_KVM_2, KVM_BOARD_LINE_KVM_3, KVM_BOARD_LINE_KVM_4};
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        fx_boot(2);
        TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, fx_status().state);
        C.asserted = lines[i];
        expect_rejected_without_hal(KVM_CTRL_ERR_BUSY, 1);
        TEST_ASSERT_FALSE(fx_status().fault);
        C.asserted = KVM_BOARD_LINE_COUNT; /* 線が無ければ読める */
        bool p, h;
        TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
    }
}

void test_busy_when_an_operation_is_pending_even_if_idle(void) {
    /* 防御: pending の操作があれば、kvm_logic が IDLE でも読まない。完了・中断済みの操作は妨げない */
    const kvm_ctrl_op_kind_t kinds[] = {KVM_CTRL_OP_SELECT, KVM_CTRL_OP_POWER_PRESS, KVM_CTRL_OP_POWER_RESET, KVM_CTRL_OP_POWER_FORCE};
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        fx_boot(2);
        TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, fx_status().state);
        C.has_last_op = true;
        C.last_op.op_id = 1;
        C.last_op.kind = kinds[i];
        C.last_op.channel = 2;
        C.last_op.result = KVM_CTRL_OP_PENDING;
        expect_rejected_without_hal(KVM_CTRL_ERR_BUSY, 1);
        TEST_ASSERT_FALSE(fx_status().fault);
        bool p, h;
        C.last_op.result = KVM_CTRL_OP_COMPLETED;
        TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
        C.last_op.result = KVM_CTRL_OP_ABORTED;
        TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
    }
    /* has_last_op が false なら、last_op の中身（ゼロ = SELECT / PENDING）は見ない */
    fx_boot(2);
    C.has_last_op = false;
    memset(&C.last_op, 0, sizeof(C.last_op));
    TEST_ASSERT_EQUAL(KVM_CTRL_OP_PENDING, C.last_op.result);
    bool p, h;
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
}

/* ====================================================================================================
 * HAL の戻り値
 * ================================================================================================== */

void test_hal_busy_is_busy_and_not_a_fault(void) {
    fx_boot(2);
    mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_BUSY);
    unsigned reads = hal_reads();
    bool p = true, h = true;
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_BUSY, kvm_ctrl_read_pc_led(&C, 3, &p, &h));
    TEST_ASSERT_EQUAL_UINT(reads + 1, hal_reads()); /* HAL は呼んでいる */
    TEST_ASSERT_FALSE(p);
    TEST_ASSERT_FALSE(h);
    TEST_ASSERT_FALSE(fx_status().fault);
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_RELEASE_ALL)); /* 緊急の release_all もしない */
    TEST_ASSERT_EQUAL_UINT8(2, C.board_addr);
    /* 次の読み出し・tick・切替は普通に動く */
    mock_set_read_pc_led_ret(&M, 0);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 3, &p, &h));
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_step());
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 1, NULL));
}

void test_real_mock_busy_when_a_board_line_is_active(void) {
    /* ボードの線が有効なのに、kvm_ctrl はそれを知らない（ボードのタイマーが解除する前など）: モックが BUSY を返す。
     * kvm_ctrl は BUSY を返し、フォールトにしない。モックは、線が有効なときに呼ばれたことを違反として残す */
    fx_boot(2);
    mock_set_led_channel(&M, 2);
    M.active[KVM_BOARD_LINE_RESET] = true;
    M.deadline_ms[KVM_BOARD_LINE_RESET] = T + 100;
    bool p = true, h = true;
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_BUSY, kvm_ctrl_read_pc_led(&C, 3, &p, &h));
    TEST_ASSERT_FALSE(p);
    TEST_ASSERT_FALSE(h);
    TEST_ASSERT_TRUE(M.viol_read_pc_led_while_active);
    TEST_ASSERT_EQUAL_UINT(0, M.addr_changes); /* A0/A1 には触れていない */
    TEST_ASSERT_EQUAL_UINT8(2, M.addr);
    TEST_ASSERT_FALSE(fx_status().fault);
}

void test_hal_read_failure_is_read_failed_and_not_a_fault(void) {
    const int rets[] = {-1, -4, -100, 1, 7}; /* -1: 読めない。それ以外の負と、契約外の正も READ_FAILED */
    for (size_t i = 0; i < sizeof(rets) / sizeof(rets[0]); i++) {
        fx_boot(2);
        mock_set_pc_led(&M, 3, true, true);
        mock_set_read_pc_led_ret(&M, rets[i]);
        bool p = true, h = true;
        TEST_ASSERT_EQUAL_MESSAGE(KVM_CTRL_ERR_READ_FAILED, kvm_ctrl_read_pc_led(&C, 3, &p, &h), "not READ_FAILED");
        TEST_ASSERT_EQUAL_UINT(1, hal_reads());
        TEST_ASSERT_FALSE(p); /* 失敗のときは値を返さない */
        TEST_ASSERT_FALSE(h);
        TEST_ASSERT_FALSE(fx_status().fault);
        TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_RELEASE_ALL));
        TEST_ASSERT_EQUAL_UINT8(2, C.board_addr); /* ボードが元に戻す契約（モックも戻す） */
        TEST_ASSERT_EQUAL_UINT8(2, M.addr);
        TEST_ASSERT_FALSE(mock_violated(&M));
        mock_set_read_pc_led_ret(&M, 0);
        TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 3, &p, &h));
        TEST_ASSERT_TRUE(p);
        TEST_ASSERT_TRUE(h);
    }
}

void test_mock_fail_nth_is_read_failed_once(void) {
    fx_boot(2);
    mock_fail_nth(&M, MOCK_FN_READ_PC_LED, 2);
    bool p, h;
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_READ_FAILED, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
    TEST_ASSERT_FALSE(fx_status().fault);
    TEST_ASSERT_EQUAL_UINT8(2, M.addr);
}

void test_hal_addr_error_latches_fault_and_releases_all(void) {
    for (uint8_t ch = 1; ch <= 4; ch++) {
        fx_boot(2);
        mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_ADDR);
        bool p = true, h = true;
        TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, kvm_ctrl_read_pc_led(&C, ch, &p, &h));
        TEST_ASSERT_FALSE(p);
        TEST_ASSERT_FALSE(h);
        kvm_ctrl_status_t st = fx_status();
        TEST_ASSERT_TRUE(st.fault);
        TEST_ASSERT_EQUAL(KVM_CTRL_FAULT_PC_LED_ADDR, st.fault_reason);
        TEST_ASSERT_EQUAL_UINT(1, mock_calls(&M, MOCK_FN_RELEASE_ALL)); /* 緊急の release_all */
        TEST_ASSERT_EQUAL(0, mock_active_count(&M));
        /* モックは A0/A1 を戻していない(ボードの実際のアドレスは分からなくなる)。kvm_ctrl の board_addr は変えない */
        TEST_ASSERT_EQUAL_UINT8(ch, M.addr);
        TEST_ASSERT_EQUAL_UINT8(2, C.board_addr);

        /* その後の要求は hw_fault。HAL は呼ばない */
        mock_reset_calls(&M);
        TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, kvm_ctrl_select(&C, 1, NULL));
        TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, kvm_ctrl_select(&C, 2, NULL));
        TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, kvm_ctrl_power(&C, 2, KVM_CTRL_POWER_PRESS, NULL));
        mock_set_read_pc_led_ret(&M, 0);
        expect_rejected_without_hal(KVM_CTRL_ERR_FAULT, 1);
        /* tick は release_all の再試行だけ。set_addr も assert_line もしない */
        TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, fx_step());
        TEST_ASSERT_EQUAL_UINT(1, mock_calls(&M, MOCK_FN_RELEASE_ALL));
        TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_SET_ADDR));
        TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_ASSERT_LINE));
        TEST_ASSERT_EQUAL(KVM_CTRL_FAULT_PC_LED_ADDR, fx_status().fault_reason);
    }
}

void test_hal_addr_error_keeps_the_first_fault_reason(void) {
    /* すでにラッチ済みなら、read_pc_led は HAL を呼ばず、理由も変わらない */
    fx_boot(2);
    mock_fail_nth(&M, MOCK_FN_READ_LED, 1);
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, fx_step());
    mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_ADDR);
    expect_rejected_without_hal(KVM_CTRL_ERR_FAULT, 1);
    TEST_ASSERT_EQUAL(KVM_CTRL_FAULT_READ_LED, fx_status().fault_reason);
}

void test_hal_addr_error_with_failing_release_all_still_latches(void) {
    fx_boot(2);
    mock_fail_all(&M, MOCK_FN_RELEASE_ALL, true);
    mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_ADDR);
    bool p, h;
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, kvm_ctrl_read_pc_led(&C, 1, &p, &h));
    TEST_ASSERT_EQUAL(KVM_CTRL_FAULT_PC_LED_ADDR, fx_status().fault_reason);
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, fx_step());
}

void test_busy_and_addr_error_codes_are_distinct_from_read_failed(void) {
    /* 契約の数値（INTERFACES.md 6.6）。-1 は「読めない」 */
    TEST_ASSERT_EQUAL_INT(-2, KVM_BOARD_ERR_BUSY);
    TEST_ASSERT_EQUAL_INT(-3, KVM_BOARD_ERR_ADDR);
    /* -1 と -4 は READ_FAILED（フォールトにしない）、-2 は BUSY、-3 はフォールト */
    const int rets[] = {-1, -2, -3, -4};
    const kvm_ctrl_result_t want[] = {KVM_CTRL_ERR_READ_FAILED, KVM_CTRL_ERR_BUSY, KVM_CTRL_ERR_FAULT, KVM_CTRL_ERR_READ_FAILED};
    for (size_t i = 0; i < 4; i++) {
        fx_boot(2);
        mock_set_read_pc_led_ret(&M, rets[i]);
        bool p, h;
        TEST_ASSERT_EQUAL_MESSAGE(want[i], kvm_ctrl_read_pc_led(&C, 1, &p, &h), "wrong mapping of the HAL return value");
        TEST_ASSERT_EQUAL_INT(want[i] == KVM_CTRL_ERR_FAULT, fx_status().fault);
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_invalid_params);
    RUN_TEST(test_not_ready_when_not_initialized);
    RUN_TEST(test_not_supported_when_hal_has_no_read_pc_led);
    RUN_TEST(test_fault_latched_returns_fault_without_hal);
    RUN_TEST(test_not_supported_takes_priority_over_fault);
    RUN_TEST(test_success_returns_values_and_restores_addr);
    RUN_TEST(test_read_does_not_disturb_later_switch);
    RUN_TEST(test_busy_in_every_non_idle_state_and_hal_not_called);
    RUN_TEST(test_busy_for_every_non_idle_logic_state_without_pending_op_or_line);
    RUN_TEST(test_busy_when_a_line_is_asserted_even_if_idle);
    RUN_TEST(test_busy_when_an_operation_is_pending_even_if_idle);
    RUN_TEST(test_hal_busy_is_busy_and_not_a_fault);
    RUN_TEST(test_real_mock_busy_when_a_board_line_is_active);
    RUN_TEST(test_hal_read_failure_is_read_failed_and_not_a_fault);
    RUN_TEST(test_mock_fail_nth_is_read_failed_once);
    RUN_TEST(test_hal_addr_error_latches_fault_and_releases_all);
    RUN_TEST(test_hal_addr_error_keeps_the_first_fault_reason);
    RUN_TEST(test_hal_addr_error_with_failing_release_all_still_latches);
    RUN_TEST(test_busy_and_addr_error_codes_are_distinct_from_read_failed);
    return UNITY_END();
}
