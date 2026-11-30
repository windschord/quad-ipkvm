/*
 * PC の PWR/HDD LED の周期読み出し（kvm_ctrl_tick の末尾。config.pc_led_poll_ms。docs/WEB_API.md 7.1 の pc_led）。
 *
 * 契約の要点: A0/A1 は ATX の 74HC139 と PC の LED の 74HC4052 で共通。周期読み出しは、kvm_logic が IDLE で、
 * 線が有効でなく、pending の操作がないときだけ HAL を呼ぶ。そうでなければ HAL を呼ばず、次の tick で再試行する
 * （読む順序・間隔は進めない）。
 */
#include "kc_common.h"

void setUp(void) { fx_reset(1); }
void tearDown(void) {}

static unsigned hal_reads(void) { return mock_calls(&M, MOCK_FN_READ_PC_LED); }

/* read_pc_led の呼び出しのチャンネルを、記録の順に並べた文字列（"1234" など） */
static const char *read_seq(void) {
    static char buf[256];
    size_t n = 0;
    buf[0] = '\0';
    for (size_t i = 0; i < M.log_len && n + 2 < sizeof(buf); i++) {
        if (M.log[i].fn == MOCK_FN_READ_PC_LED) {
            buf[n++] = (char)('0' + M.log[i].arg);
            buf[n] = '\0';
        }
    }
    return buf;
}

/* ch を選択中・IDLE まで進めて、記録を消す。poll_ms は init の前に設定する */
static void boot_poll(uint8_t ch, uint32_t poll_ms) {
    fx_reset(1);
    CFG.pc_led_poll_ms = poll_ms;
    mock_set_led_channel(&M, ch);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    fx_tick(0);
    for (int i = 0; i < 6; i++) fx_step();
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, fx_status().state);
}

/* ====================================================================================================
 * 無効
 * ================================================================================================== */

void test_disabled_by_default(void) {
    kvm_ctrl_config_default(&CFG);
    TEST_ASSERT_EQUAL_UINT32(0, CFG.pc_led_poll_ms);
    fx_boot(2); /* 既定の設定（pc_led_poll_ms = 0） */
    fx_steps(300);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_FALSE(st.pc_led_enabled);
    for (int i = 0; i < 4; i++) TEST_ASSERT_FALSE(st.pc_led[i].valid);
    TEST_ASSERT_FALSE(mock_violated(&M));
}

void test_disabled_when_hal_has_no_read_pc_led(void) {
    fx_reset(1);
    CFG.pc_led_poll_ms = 100;
    mock_set_led_channel(&M, 2);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    kvm_board_hal_t hal = mock_hal(&M);
    hal.read_pc_led = NULL;
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_init(&C, &CFG, &hal));
    fx_tick(0);
    fx_steps(300);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_FALSE(st.pc_led_enabled);
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, st.state);
    TEST_ASSERT_FALSE(st.fault);
}

/* ====================================================================================================
 * 順序・間隔・値・経過時間
 * ================================================================================================== */

void test_round_robin_one_channel_per_interval(void) {
    boot_poll(2, 100);
    mock_set_pc_led(&M, 1, true, false);
    mock_set_pc_led(&M, 2, false, true);
    mock_set_pc_led(&M, 3, true, true);
    mock_set_pc_led(&M, 4, false, false);
    mock_reset_calls(&M);

    /* boot_poll の間は、IDLE になる前なので BUSY（HAL を呼ばない）。IDLE になった最初の tick で 1 回目を読んでいるはず
     * （記録を消した後なので、ここでは次の間隔から数える）。100 ms 経つごとに 1 チャンネルずつ、1→2→3→4→1 */
    fx_steps(10); /* 100 ms */
    fx_steps(10);
    fx_steps(10);
    fx_steps(10);
    fx_steps(10);
    TEST_ASSERT_TRUE_MESSAGE(hal_reads() >= 4, "at least one full round after 500 ms");
    const char *seq = read_seq();
    /* 連続する呼び出しは、チャンネルが 1 つずつ進む（巡回）。先頭の位置は問わない */
    for (size_t i = 1; seq[i]; i++) {
        int prev = seq[i - 1] - '0';
        int cur = seq[i] - '0';
        TEST_ASSERT_EQUAL_INT_MESSAGE(prev % 4 + 1, cur, seq);
    }
    /* 100 ms に 1 回を超えない（500 ms で最大 6 回: 先頭の 1 回 + 5 回） */
    TEST_ASSERT_TRUE_MESSAGE(hal_reads() <= 6, seq);
    TEST_ASSERT_FALSE(mock_violated(&M));
    TEST_ASSERT_FALSE(fx_status().fault);
    /* ボードの A0/A1 は、読むたびに元の 2 に戻る */
    TEST_ASSERT_EQUAL_UINT8(2, M.addr);
    TEST_ASSERT_EQUAL_UINT8(2, C.board_addr);
    /* ATX と KVM の線は動かさない */
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_ASSERT_LINE));
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_RELEASE_LINE));
    TEST_ASSERT_EQUAL_STRING("", fx_trace_from(0));
}

void test_not_read_before_interval_elapsed(void) {
    boot_poll(2, 1000);
    /* boot_poll で、IDLE になった tick に 1 回読んでいる（pc_led_polled）。次は 1000 ms 後 */
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
    const uint64_t first_ms = C.pc_led_last_ms; /* IDLE になって、最初に読んだ tick の時刻 */
    mock_reset_calls(&M);
    while (T + 10 < first_ms + 1000) { /* 間隔の 10 ms 手前まで: まだ読まない */
        fx_step();
        TEST_ASSERT_EQUAL_UINT(0, hal_reads());
    }
    fx_step();    /* ちょうど 1000 ms 後: 読む */
    TEST_ASSERT_EQUAL_UINT64(first_ms + 1000, T);
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
    fx_steps(50); /* 次の間隔までは、読まない */
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
}

void test_values_and_age_in_status(void) {
    boot_poll(2, 100);
    mock_set_pc_led(&M, 1, true, false);
    mock_set_pc_led(&M, 2, false, true);
    mock_set_pc_led(&M, 3, true, true);
    mock_set_pc_led(&M, 4, false, false);
    fx_steps(60); /* 600 ms: 全チャンネルを 1 回以上読んだ */
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_TRUE(st.pc_led_enabled);
    const bool exp_pwr[4] = {true, false, true, false};
    const bool exp_hdd[4] = {false, true, true, false};
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_TRUE_MESSAGE(st.pc_led[i].valid, "all channels read");
        TEST_ASSERT_EQUAL_INT(exp_pwr[i], st.pc_led[i].pwr);
        TEST_ASSERT_EQUAL_INT(exp_hdd[i], st.pc_led[i].hdd);
        /* 経過時間: 最後に読んでから、直近の tick まで。全チャンネルの読み出しの周期（400 ms）を超えない */
        TEST_ASSERT_TRUE(st.pc_led[i].age_ms <= 400 + 10);
    }
    /* 値が変わっても、次に読まれるまでは古いまま。経過時間は tick のたびに増える */
    mock_set_pc_led(&M, 1, false, true);
    uint32_t a0 = fx_status().pc_led[0].age_ms;
    fx_step();
    uint32_t a1 = fx_status().pc_led[0].age_ms;
    TEST_ASSERT_TRUE(a1 == a0 + 10 || a1 == 0); /* 10 ms 増える（その tick で読み直したら 0 に戻る） */
}

/* 経過時間は、チャンネルごとに「そのチャンネルを読んだ時刻」から数える（最後に読んだ時刻から全チャンネルを数えない）。
 * 100 ms 間隔で連続して 4 チャンネルを読んだ直後は、読んだ順に 300 / 200 / 100 / 0 ms になる */
void test_age_is_per_channel(void) {
    boot_poll(2, 100);
    mock_reset_calls(&M);
    int guard = 0;
    while (hal_reads() < 4 && guard++ < 200) fx_step(); /* 4 回目を読んだ tick で止める */
    TEST_ASSERT_EQUAL_UINT(4, hal_reads());
    const char *seq = read_seq(); /* 読んだ順（連続する 4 チャンネル） */
    kvm_ctrl_status_t st = fx_status();
    for (int k = 0; k < 4; k++) {
        const kvm_ctrl_pc_led_t *l = &st.pc_led[seq[k] - '1'];
        TEST_ASSERT_TRUE(l->valid);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)(3 - k) * 100u, l->age_ms, seq);
    }
}

void test_age_saturates_at_uint32_max(void) {
    boot_poll(2, 100);
    fx_steps(60);
    /* 内部の読んだ時刻を大昔にして、頭打ちを確認する */
    C.pc_led[0].read_ms = 0;
    C.now_ms = (uint64_t)UINT32_MAX + 12345u;
    kvm_ctrl_status_t st;
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_get_status(&C, &st));
    TEST_ASSERT_TRUE(st.pc_led[0].valid);
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, st.pc_led[0].age_ms);
}

/* ====================================================================================================
 * 読めないとき（BUSY: 進めない、IDLE でない間は HAL を呼ばない）
 * ================================================================================================== */

void test_busy_during_atx_pulse_does_not_call_hal_and_resumes(void) {
    boot_poll(2, 100);
    fx_steps(5);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_power(&C, 2, KVM_CTRL_POWER_PRESS, NULL));
    mock_reset_calls(&M);
    /* ATX の準備〜パルス〜終わるまで、HAL の read_pc_led を呼ばない（A0/A1 は ATX と共有） */
    int guard = 0;
    while (fx_status().state == KVM_CTRL_STATE_ATX && guard++ < 100) {
        TEST_ASSERT_EQUAL_UINT(0, hal_reads());
        fx_step();
    }
    TEST_ASSERT_TRUE(guard < 100);
    /* 終わった tick では、線を解除した「後」なら読んでよい。読んでいるなら、解除より前ではないこと */
    int rel = fx_find(MOCK_FN_RELEASE_LINE, 0);
    TEST_ASSERT_TRUE_MESSAGE(rel >= 0, "the ATX line was released");
    int first_read = fx_find(MOCK_FN_READ_PC_LED, 0);
    if (first_read >= 0) TEST_ASSERT_TRUE_MESSAGE(first_read > rel, "read_pc_led before the ATX line was released");
    TEST_ASSERT_FALSE(mock_violated(&M));
    /* ATX が終わって IDLE に戻ったら、また読む */
    fx_steps(60);
    TEST_ASSERT_TRUE(hal_reads() >= 1);
    TEST_ASSERT_FALSE(mock_violated(&M));
    TEST_ASSERT_FALSE(fx_status().fault);
}

void test_busy_during_switch_does_not_call_hal(void) {
    boot_poll(2, 100);
    fx_steps(5);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 3, NULL));
    mock_reset_calls(&M);
    int guard = 0;
    while (fx_status().state == KVM_CTRL_STATE_SWITCHING && guard++ < 400) {
        TEST_ASSERT_EQUAL_UINT(0, hal_reads());
        fx_step();
    }
    TEST_ASSERT_TRUE(guard < 400);
    /* 切替が終わった tick では、ボタンを離した「後」なら読んでよい。読んでいるなら、離すより前ではないこと */
    int rel = fx_find(MOCK_FN_RELEASE_LINE, 0);
    TEST_ASSERT_TRUE_MESSAGE(rel >= 0, "the KVM button was released");
    int first_read = fx_find(MOCK_FN_READ_PC_LED, 0);
    if (first_read >= 0) TEST_ASSERT_TRUE_MESSAGE(first_read > rel, "read_pc_led before the KVM button was released");
    TEST_ASSERT_FALSE(mock_violated(&M));
}

void test_board_busy_retries_next_tick_without_advancing(void) {
    boot_poll(2, 100);
    mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_BUSY);
    mock_reset_calls(&M);
    fx_steps(30);
    unsigned busy_reads = hal_reads();
    TEST_ASSERT_TRUE_MESSAGE(busy_reads >= 20, "retried on (almost) every tick while the board says BUSY");
    /* 順序は進まない: 同じチャンネルを繰り返し呼ぶ */
    const char *seq = read_seq();
    for (size_t i = 1; seq[i]; i++) TEST_ASSERT_EQUAL_CHAR(seq[0], seq[i]);
    TEST_ASSERT_FALSE(fx_status().fault);
    /* BUSY が解ければ、そのチャンネルから読めて、次へ進む */
    mock_set_read_pc_led_ret(&M, 0);
    mock_reset_calls(&M);
    fx_steps(30);
    const char *seq2 = read_seq();
    TEST_ASSERT_EQUAL_CHAR(seq[0], seq2[0]);
    TEST_ASSERT_EQUAL_CHAR((char)(((seq[0] - '1') + 1) % 4 + '1'), seq2[1]);
}

/* ====================================================================================================
 * 読めなかった・フォールト
 * ================================================================================================== */

void test_read_failure_invalidates_channel_and_advances(void) {
    boot_poll(2, 100);
    mock_set_pc_led(&M, 1, true, true);
    mock_set_pc_led(&M, 2, true, true);
    mock_set_pc_led(&M, 3, true, true);
    mock_set_pc_led(&M, 4, true, true);
    fx_steps(60);
    kvm_ctrl_status_t st = fx_status();
    for (int i = 0; i < 4; i++) TEST_ASSERT_TRUE(st.pc_led[i].valid);

    /* 次の読み出しを失敗させる（-1 は、フォールトにしない） */
    mock_set_read_pc_led_ret(&M, -1);
    mock_reset_calls(&M);
    fx_steps(10); /* 100 ms: 1 回読む（失敗） */
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
    const int failed = read_seq()[0] - '1';
    st = fx_status();
    TEST_ASSERT_FALSE(st.fault);
    TEST_ASSERT_FALSE_MESSAGE(st.pc_led[failed].valid, "a failed read invalidates only that channel");
    for (int i = 0; i < 4; i++) {
        if (i != failed) TEST_ASSERT_TRUE(st.pc_led[i].valid);
    }
    /* 失敗しても、次のチャンネルへ進む（毎 tick で同じチャンネルを失敗し続けない） */
    mock_reset_calls(&M);
    fx_steps(10);
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
    TEST_ASSERT_EQUAL_CHAR((char)((failed + 1) % 4 + '1'), read_seq()[0]);
}

void test_addr_restore_failure_latches_fault(void) {
    boot_poll(2, 100);
    mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_ADDR);
    mock_reset_calls(&M);
    /* ボードが A0/A1 を戻せなかった（ERR_ADDR）のは、読んだ tick。その tick の戻り値が FAULT でなければならない */
    int guard = 0;
    kvm_ctrl_result_t r = KVM_CTRL_OK;
    while (hal_reads() == 0 && guard++ < 50) r = fx_step();
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
    TEST_ASSERT_EQUAL_MESSAGE(KVM_CTRL_ERR_FAULT, r, "the tick that hit ERR_ADDR must report the fault");
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_TRUE(st.fault);
    TEST_ASSERT_EQUAL(KVM_CTRL_FAULT_PC_LED_ADDR, st.fault_reason);
    /* フォールト後は、周期読み出しもしない（release_all の再試行だけ） */
    mock_reset_calls(&M);
    fx_steps(50);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
}

void test_poll_stops_after_other_fault(void) {
    boot_poll(2, 100);
    mock_fail_nth(&M, MOCK_FN_READ_LED, 1);
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, fx_step());
    mock_reset_calls(&M);
    fx_steps(50);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_disabled_by_default);
    RUN_TEST(test_disabled_when_hal_has_no_read_pc_led);
    RUN_TEST(test_round_robin_one_channel_per_interval);
    RUN_TEST(test_not_read_before_interval_elapsed);
    RUN_TEST(test_values_and_age_in_status);
    RUN_TEST(test_age_is_per_channel);
    RUN_TEST(test_age_saturates_at_uint32_max);
    RUN_TEST(test_busy_during_atx_pulse_does_not_call_hal_and_resumes);
    RUN_TEST(test_busy_during_switch_does_not_call_hal);
    RUN_TEST(test_board_busy_retries_next_tick_without_advancing);
    RUN_TEST(test_read_failure_invalidates_channel_and_advances);
    RUN_TEST(test_addr_restore_failure_latches_fault);
    RUN_TEST(test_poll_stops_after_other_fault);
    return UNITY_END();
}
