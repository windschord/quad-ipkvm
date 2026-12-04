/*
 * 表示中の PC の PWR/HDD LED の高速読み出し（kvm_ctrl_tick。config.pc_led_active_poll_ms。docs/INTERFACES.md 6.7）。
 *
 * 契約の要点: 表示中の PC は、ATX の A0/A1（board_addr）がすでにその PC を向いている。ボードは、channel が直前に set_addr で
 * 設定したアドレスと同じなら、A0/A1 に触れず、線が有効でも読む。kvm_ctrl は、pc_led_active_poll_ms ごとに、board_addr の
 * チャンネルを HAL で直接読む（kvm_logic の状態・pending の操作・有効な線に関係なく）。ATX の出力と A0/A1 の適用順は変えない。
 * 旧ドライバ（同じチャンネルでも、線が有効なら BUSY）でも安全: BUSY は「読めなかっただけ」。
 */
#include "kc_common.h"

void setUp(void) { fx_reset(1); }
void tearDown(void) {}

static unsigned hal_reads(void) { return mock_calls(&M, MOCK_FN_READ_PC_LED); }

/* ch を選択中・IDLE まで進める。poll_ms（周期）と active_ms（高速）は init の前に設定する。記録は消さない */
static void boot_active(uint8_t ch, uint32_t poll_ms, uint32_t active_ms) {
    fx_reset(1);
    CFG.pc_led_poll_ms = poll_ms;
    CFG.pc_led_active_poll_ms = active_ms;
    mock_set_led_channel(&M, ch);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    fx_tick(0);
    for (int i = 0; i < 6; i++) fx_step();
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, fx_status().state);
    TEST_ASSERT_EQUAL_UINT8(ch, fx_status().active_channel);
}

/* 記録の中の read_pc_led の呼び出しを、順に取り出す（i 番目。無ければ NULL） */
static const mock_call_t *read_at(unsigned i) {
    unsigned seen = 0;
    for (size_t k = 0; k < M.log_len; k++) {
        if (M.log[k].fn == MOCK_FN_READ_PC_LED) {
            if (seen == i) return &M.log[k];
            seen++;
        }
    }
    return NULL;
}

/* 記録の read_pc_led のうち、チャンネルが ch のものの数（ret が ret_filter（-100 = 問わない）） */
static unsigned reads_of(int ch, int ret_filter) {
    unsigned n = 0;
    for (size_t k = 0; k < M.log_len; k++) {
        if (M.log[k].fn != MOCK_FN_READ_PC_LED) continue;
        if (ch != 0 && M.log[k].arg != ch) continue;
        if (ret_filter != -100 && M.log[k].ret != ret_filter) continue;
        n++;
    }
    return n;
}

/* 記録を先頭からたどり、すべての read_pc_led のチャンネルが、その時点の A0/A1（初期値 initial。set_addr で更新）と同じこと。
 * 読んだ回数を返す */
static unsigned check_reads_follow_addr(uint8_t initial) {
    uint8_t cur = initial;
    unsigned n = 0;
    for (size_t k = 0; k < M.log_len; k++) {
        const mock_call_t *e = &M.log[k];
        if (e->fn == MOCK_FN_SET_ADDR && e->ret == 0) cur = (uint8_t)e->arg;
        if (e->fn == MOCK_FN_READ_PC_LED) {
            TEST_ASSERT_EQUAL_INT_MESSAGE(cur, e->arg, "a fast read must be of the channel A0/A1 point at");
            n++;
        }
    }
    return n;
}

/* ====================================================================================================
 * (f) 無効
 * ================================================================================================== */

void test_default_config_has_no_active_poll(void) {
    kvm_ctrl_config_t c;
    memset(&c, 0xAB, sizeof(c));
    kvm_ctrl_config_default(&c);
    TEST_ASSERT_EQUAL_UINT32(0, c.pc_led_active_poll_ms);
    TEST_ASSERT_EQUAL_UINT32(0, c.pc_led_poll_ms);
}

void test_disabled_reads_nothing_when_both_intervals_are_zero(void) {
    boot_active(2, 0, 0);
    mock_reset_calls(&M);
    fx_steps(300);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_FALSE(st.pc_led_enabled);
    for (int i = 0; i < 4; i++) TEST_ASSERT_FALSE(st.pc_led[i].valid);
}

void test_zero_active_interval_keeps_the_periodic_read_of_every_channel_including_board_addr(void) {
    boot_active(2, 100, 0);
    mock_reset_calls(&M);
    fx_steps(100); /* 1000 ms */
    TEST_ASSERT_TRUE(reads_of(2, -100) >= 2); /* 周期読み出しが、表示中のチャンネルも読む（従来どおり） */
    TEST_ASSERT_TRUE(reads_of(1, -100) >= 2);
    TEST_ASSERT_TRUE(reads_of(3, -100) >= 2);
    TEST_ASSERT_TRUE(reads_of(4, -100) >= 2);
    TEST_ASSERT_TRUE(fx_status().pc_led_enabled);
    TEST_ASSERT_FALSE(mock_violated(&M));
}

void test_pc_led_enabled_follows_either_interval_and_the_hal(void) {
    boot_active(2, 0, 50);
    TEST_ASSERT_TRUE(fx_status().pc_led_enabled); /* 高速だけ */
    boot_active(2, 100, 0);
    TEST_ASSERT_TRUE(fx_status().pc_led_enabled); /* 周期だけ */
    boot_active(2, 100, 50);
    TEST_ASSERT_TRUE(fx_status().pc_led_enabled);
    boot_active(2, 0, 0);
    TEST_ASSERT_FALSE(fx_status().pc_led_enabled);
    /* HAL が NULL なら、どちらの間隔があっても無効（HAL は呼ばない） */
    fx_reset(1);
    CFG.pc_led_poll_ms = 100;
    CFG.pc_led_active_poll_ms = 50;
    mock_set_led_channel(&M, 2);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    kvm_board_hal_t hal = mock_hal(&M);
    hal.read_pc_led = NULL;
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_init(&C, &CFG, &hal));
    fx_tick(0);
    fx_steps(300);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
    TEST_ASSERT_FALSE(fx_status().pc_led_enabled);
    TEST_ASSERT_FALSE(fx_status().fault);
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, fx_status().state);
}

/* ====================================================================================================
 * (a) 間隔・チャンネル・now_ms
 * ================================================================================================== */

void test_reads_only_the_board_addr_channel_at_the_interval(void) {
    boot_active(2, 0, 50);
    mock_set_pc_led(&M, 2, true, false);
    mock_reset_calls(&M);
    fx_steps(50); /* 500 ms */
    TEST_ASSERT_EQUAL_UINT(10, hal_reads());
    TEST_ASSERT_EQUAL_UINT(10, reads_of(2, 0));
    for (unsigned i = 1; i < 10; i++) {
        TEST_ASSERT_EQUAL_UINT64_MESSAGE(50, read_at(i)->at_ms - read_at(i - 1)->at_ms, "exactly one interval apart");
    }
    /* A0/A1 に触れない（周期読み出しは無効）。ATX と KVM の線も動かさない */
    TEST_ASSERT_EQUAL_UINT(0, M.addr_changes);
    TEST_ASSERT_EQUAL_UINT8(2, M.addr);
    TEST_ASSERT_EQUAL_STRING("", fx_trace());
    TEST_ASSERT_FALSE(mock_violated(&M));
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_TRUE(st.pc_led[1].valid);
    TEST_ASSERT_TRUE(st.pc_led[1].pwr);
    TEST_ASSERT_FALSE(st.pc_led[1].hdd);
    TEST_ASSERT_FALSE(st.pc_led[2].valid); /* 表示中でないチャンネルは読まない */
    TEST_ASSERT_FALSE(st.pc_led[3].valid);
    TEST_ASSERT_TRUE_MESSAGE(st.pc_led[1].age_ms <= 40, "refreshed within one interval");
}

void test_reads_each_displayed_channel_1_to_4(void) {
    for (uint8_t ch = 1; ch <= 4; ch++) {
        boot_active(ch, 0, 10);
        mock_set_pc_led(&M, ch, (ch & 1) != 0, (ch & 2) != 0);
        mock_reset_calls(&M);
        fx_steps(5);
        TEST_ASSERT_EQUAL_UINT(5, hal_reads());
        TEST_ASSERT_EQUAL_UINT(5, reads_of(ch, 0));
        kvm_ctrl_status_t st = fx_status();
        for (int i = 0; i < 4; i++) {
            if (i == ch - 1) {
                TEST_ASSERT_TRUE(st.pc_led[i].valid);
                TEST_ASSERT_EQUAL_INT((ch & 1) != 0, st.pc_led[i].pwr);
                TEST_ASSERT_EQUAL_INT((ch & 2) != 0, st.pc_led[i].hdd);
                TEST_ASSERT_EQUAL_UINT32(0, st.pc_led[i].age_ms);
            }
        }
    }
}

void test_first_read_is_at_the_first_tick_then_one_interval_later(void) {
    fx_reset(1);
    CFG.pc_led_active_poll_ms = 50;
    mock_set_led_channel(&M, 2);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    fx_tick(0);
    TEST_ASSERT_EQUAL_UINT(1, hal_reads()); /* 最初の tick で読む（間隔を待たない）。board_addr は init で 1 */
    TEST_ASSERT_EQUAL_INT(1, read_at(0)->arg);
    fx_steps(4); /* 10..40 ms: まだ読まない */
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
    fx_step(); /* 50 ms: ちょうど間隔で読む */
    TEST_ASSERT_EQUAL_UINT(2, hal_reads());
    TEST_ASSERT_EQUAL_UINT64(50, read_at(1)->at_ms);
    fx_steps(4);
    TEST_ASSERT_EQUAL_UINT(2, hal_reads());
    fx_step(); /* 100 ms */
    TEST_ASSERT_EQUAL_UINT(3, hal_reads());
}

void test_interval_is_counted_from_now_ms_not_from_the_tick_count(void) {
    /* tick が 20 ms 刻みで、間隔が 50 ms: 40 ms ではまだ読まず、60 ms で読む（経過 >= 間隔） */
    fx_reset(1);
    CFG.pc_led_active_poll_ms = 50;
    mock_set_led_channel(&M, 1);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    fx_tick(0);
    for (int i = 1; i <= 30; i++) fx_tick((uint64_t)i * 20);
    TEST_ASSERT_EQUAL_UINT(1 + 10, hal_reads()); /* 0, 60, 120, ..., 600 ms */
    for (unsigned i = 1; i < hal_reads(); i++) {
        TEST_ASSERT_EQUAL_UINT64(60, read_at(i)->at_ms - read_at(i - 1)->at_ms);
    }
}

void test_interval_of_one_reads_on_every_tick_and_a_long_interval_rarely(void) {
    boot_active(2, 0, 1);
    mock_reset_calls(&M);
    fx_steps(20);
    TEST_ASSERT_EQUAL_UINT(20, hal_reads());
    boot_active(2, 0, 1000);
    mock_reset_calls(&M);
    fx_steps(250); /* 2500 ms */
    TEST_ASSERT_TRUE(hal_reads() == 2 || hal_reads() == 3);
}

void test_status_value_and_age_follow_the_reads(void) {
    boot_active(2, 0, 50);
    mock_set_pc_led(&M, 2, true, false);
    fx_steps(5);
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_TRUE(st.pc_led[1].pwr);
    TEST_ASSERT_FALSE(st.pc_led[1].hdd);
    mock_set_pc_led(&M, 2, false, true);
    /* 次に読むまで古いまま。age_ms は読んだ tick から 10 ms ずつ増え、読み直すと 0 に戻る */
    uint32_t prev = fx_status().pc_led[1].age_ms;
    bool wrapped = false;
    for (int i = 0; i < 12; i++) {
        fx_step();
        st = fx_status();
        if (st.pc_led[1].age_ms == 0) {
            wrapped = true;
            TEST_ASSERT_FALSE(st.pc_led[1].pwr);
            TEST_ASSERT_TRUE(st.pc_led[1].hdd);
            prev = 0;
        } else {
            TEST_ASSERT_EQUAL_UINT32(prev + 10, st.pc_led[1].age_ms);
            prev = st.pc_led[1].age_ms;
        }
        TEST_ASSERT_TRUE(st.pc_led[1].age_ms <= 40);
    }
    TEST_ASSERT_TRUE(wrapped);
}

/* ====================================================================================================
 * (b) ATX のパルス中（線が有効）も読む
 * ================================================================================================== */

void test_reads_while_an_atx_pulse_is_active(void) {
    boot_active(2, 0, 50);
    mock_set_pc_led(&M, 2, true, false);
    fx_steps(10);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_power(&C, 2, KVM_CTRL_POWER_FORCE, NULL));
    int guard = 0;
    while (!mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE) && guard++ < 100) fx_step();
    TEST_ASSERT_TRUE(mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE));
    mock_reset_calls(&M);
    mock_set_pc_led(&M, 2, false, true); /* パルスの最中に PC の LED が変わる */
    unsigned pulse_ticks = 0;
    while (mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE) && pulse_ticks < 1000) {
        fx_step();
        pulse_ticks++;
        if (!mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE)) break;
        kvm_ctrl_status_t st = fx_status();
        TEST_ASSERT_EQUAL(KVM_CTRL_STATE_ATX, st.state);
        TEST_ASSERT_TRUE_MESSAGE(st.pc_led[1].age_ms <= 40, "refreshed during the pulse");
        if (pulse_ticks >= 6) { /* 50 ms 以内に読み直されて、新しい値になる */
            TEST_ASSERT_FALSE(st.pc_led[1].pwr);
            TEST_ASSERT_TRUE(st.pc_led[1].hdd);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(pulse_ticks > 300, "the forced power-off pulse is long");
    TEST_ASSERT_TRUE(hal_reads() >= pulse_ticks / 5 - 2);
    TEST_ASSERT_EQUAL_UINT(hal_reads(), reads_of(2, 0)); /* すべて表示中のチャンネルで、BUSY ではない */
    TEST_ASSERT_EQUAL_UINT(0, M.addr_changes);
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_SET_ADDR));
    TEST_ASSERT_EQUAL_UINT(0, mock_calls(&M, MOCK_FN_ASSERT_LINE));
    TEST_ASSERT_FALSE(mock_violated(&M));
    TEST_ASSERT_FALSE(fx_status().fault);
    check_reads_follow_addr(2);
}

void test_reads_while_each_atx_action_pulses(void) {
    const kvm_ctrl_power_action_t actions[] = {KVM_CTRL_POWER_PRESS, KVM_CTRL_POWER_RESET, KVM_CTRL_POWER_FORCE};
    const kvm_board_line_t lines[] = {KVM_BOARD_LINE_POWER, KVM_BOARD_LINE_RESET, KVM_BOARD_LINE_POWER_FORCE};
    for (int i = 0; i < 3; i++) {
        boot_active(3, 0, 10); /* 毎 tick 読む */
        TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_power(&C, 3, actions[i], NULL));
        int guard = 0;
        while (!mock_line_active(&M, lines[i]) && guard++ < 100) fx_step();
        TEST_ASSERT_TRUE(mock_line_active(&M, lines[i]));
        mock_reset_calls(&M);
        unsigned active_ticks = 0;
        guard = 0;
        while (mock_line_active(&M, lines[i]) && guard++ < 1000) {
            fx_step();
            if (mock_line_active(&M, lines[i])) active_ticks++;
        }
        TEST_ASSERT_TRUE(active_ticks >= 5);
        TEST_ASSERT_EQUAL_UINT(0, reads_of(3, KVM_BOARD_ERR_BUSY));
        TEST_ASSERT_TRUE(reads_of(3, 0) >= active_ticks); /* 線が有効だった tick のすべてで読めている */
        TEST_ASSERT_FALSE(mock_violated(&M));
    }
}

/* ====================================================================================================
 * (c) 切替中の扱い: 読むチャンネルは、その時点の A0/A1（board_addr）
 * ================================================================================================== */

void test_during_a_switch_the_read_follows_board_addr(void) {
    boot_active(2, 0, 10); /* 毎 tick 読む */
    mock_set_pc_led(&M, 2, true, false);
    mock_set_pc_led(&M, 3, false, true);
    mock_reset_calls(&M);
    fx_steps(3); /* 切替の前は、2 を読む */
    TEST_ASSERT_EQUAL_UINT(3, hal_reads());
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 3, NULL));
    fx_complete_switch(3);
    unsigned n = check_reads_follow_addr(2);
    TEST_ASSERT_TRUE(n >= 10);
    int set_addr = fx_find(MOCK_FN_SET_ADDR, 0);
    TEST_ASSERT_TRUE_MESSAGE(set_addr >= 0, "A0/A1 moved to the target");
    /* 読むのは、出力の適用の後（その tick の board_addr が決まった後）: set_addr の直後が、目標のチャンネルの読み出し */
    TEST_ASSERT_TRUE(M.log[set_addr + 1].fn == MOCK_FN_READ_PC_LED);
    TEST_ASSERT_EQUAL_INT(3, M.log[set_addr + 1].arg);
    /* set_addr の前は 2、その後は 3（set_addr と同じ tick の読み出しは、適用の後なので 3） */
    unsigned before = 0, after = 0;
    for (size_t k = 0; k < M.log_len; k++) {
        if (M.log[k].fn != MOCK_FN_READ_PC_LED) continue;
        if ((int)k < set_addr) {
            TEST_ASSERT_EQUAL_INT(2, M.log[k].arg);
            before++;
        } else {
            TEST_ASSERT_EQUAL_INT(3, M.log[k].arg);
            after++;
        }
    }
    TEST_ASSERT_TRUE(before >= 3);
    TEST_ASSERT_TRUE(after >= 5);
    /* KVM のボタンを押している間（SWITCH_PULSE）も、目標のチャンネルを読めている */
    int s = fx_find(MOCK_FN_ASSERT_LINE, 0);
    int r = fx_find(MOCK_FN_RELEASE_LINE, 0);
    TEST_ASSERT_TRUE(s >= 0 && r > s);
    unsigned during_button = 0;
    for (int k = s; k < r; k++) {
        if (M.log[k].fn == MOCK_FN_READ_PC_LED) {
            TEST_ASSERT_EQUAL_INT(3, M.log[k].arg);
            TEST_ASSERT_EQUAL_INT(0, M.log[k].ret);
            during_button++;
        }
    }
    TEST_ASSERT_TRUE(during_button >= 1);
    TEST_ASSERT_FALSE(mock_violated(&M));
    TEST_ASSERT_FALSE(fx_status().fault);
    /* 切替が終わった後、新しい表示中のチャンネル（3）の値が出る */
    fx_steps(3);
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_TRUE(st.pc_led[2].valid);
    TEST_ASSERT_FALSE(st.pc_led[2].pwr);
    TEST_ASSERT_TRUE(st.pc_led[2].hdd);
    TEST_ASSERT_TRUE(st.pc_led[2].age_ms <= 10);
}

void test_reads_follow_board_addr_through_a_timeout_revert(void) {
    boot_active(2, 0, 10);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 3, NULL));
    mock_reset_calls(&M);
    /* LED が追従しない: タイムアウトで A0/A1 を 2 に戻す（3 -> 2） */
    int guard = 0;
    while (fx_status().state != KVM_CTRL_STATE_IDLE && guard++ < 1500) fx_step();
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, fx_status().state);
    TEST_ASSERT_EQUAL_UINT8(2, fx_status().active_channel);
    TEST_ASSERT_EQUAL_UINT(2, mock_calls(&M, MOCK_FN_SET_ADDR)); /* 3 へ、2 へ戻す */
    unsigned n = check_reads_follow_addr(2);
    TEST_ASSERT_TRUE(n > 20);
    TEST_ASSERT_TRUE(reads_of(2, 0) > 0);
    TEST_ASSERT_TRUE(reads_of(3, 0) > 0);
    TEST_ASSERT_EQUAL_UINT(n, reads_of(2, 0) + reads_of(3, 0));
    TEST_ASSERT_FALSE(mock_violated(&M));
}

void test_reads_in_every_state_a_switch_or_atx_goes_through(void) {
    boot_active(2, 0, 10);
    /* 手動切替（LED が勝手に変わる）、要求の切替、ATX のすべてで、毎 tick 1 回ずつ読めている */
    unsigned seen = 0;
    int ticks = 0;
    mock_set_led_channel(&M, 4); /* 手動切替: 追従する状態になる */
    for (int pass = 0; pass < 3; pass++) {
        int guard = 0;
        bool left_idle = false;
        do {
            mock_reset_calls(&M);
            fx_step();
            ticks++;
            seen |= 1u << C.logic.state;
            if (C.logic.state != KVM_STATE_IDLE) left_idle = true;
            TEST_ASSERT_EQUAL_UINT_MESSAGE(1, reads_of(0, -100), "exactly one fast read per tick, in any kvm_logic state");
            TEST_ASSERT_EQUAL_INT(0, read_at(0)->ret);
            TEST_ASSERT_FALSE(fx_status().fault);
            TEST_ASSERT_FALSE(mock_violated(&M));
            if (C.logic.state == KVM_STATE_SWITCH_WAIT_LED) mock_set_led_channel(&M, C.logic.current_outputs.a0a1_channel);
        } while ((!left_idle || fx_status().state != KVM_CTRL_STATE_IDLE) && guard++ < 1500);
        TEST_ASSERT_TRUE(left_idle);
        if (pass == 0) TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 1, NULL));
        if (pass == 1) TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_power(&C, 1, KVM_CTRL_POWER_RESET, NULL));
    }
    const kvm_logic_state_t expect[] = {KVM_STATE_IDLE, KVM_STATE_SWITCH_WAIT_SETUP, KVM_STATE_SWITCH_PULSE,
                                        KVM_STATE_SWITCH_WAIT_LED, KVM_STATE_ATX_WAIT_SETUP, KVM_STATE_ATX_PULSE,
                                        KVM_STATE_MANUAL_TRACK_WAIT_LED};
    for (size_t i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
        TEST_ASSERT_TRUE_MESSAGE(seen & (1u << expect[i]), "the scenario must pass through this kvm_logic state");
    }
    TEST_ASSERT_TRUE(ticks > 30);
}

void test_reads_in_the_unknown_state_right_after_boot(void) {
    fx_reset(1);
    CFG.pc_led_active_poll_ms = 10;
    mock_set_led_channel(&M, 3);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    fx_tick(0);
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_UNKNOWN, fx_status().state);
    TEST_ASSERT_EQUAL_UINT(1, hal_reads()); /* UNKNOWN でも読む（board_addr = 1） */
    TEST_ASSERT_EQUAL_INT(1, read_at(0)->arg);
    TEST_ASSERT_FALSE(mock_violated(&M));
}

/* ====================================================================================================
 * (d) 旧ドライバ（同じチャンネルでも、線が有効なら BUSY）
 * ================================================================================================== */

typedef struct {
    unsigned busy_reads;      /* 線が有効だった tick で、BUSY が返った回数 */
    unsigned active_ticks;    /* 線が有効だった tick の数 */
    unsigned reads_in_pulse;  /* 線が有効だった tick での read_pc_led の呼び出し数 */
    uint32_t age_at_end;      /* パルスの最後の（線が有効だった）tick の、表示中のチャンネルの age_ms */
    bool saw_new_value;       /* パルスの間に、PC の LED の新しい値が status に出た */
} pulse_result_t;

/* ATX の強制断のパルスを、旧ドライバ（legacy）か契約どおりのドライバで走らせる。パルスの最中に PC の LED が変わる。
 * 戻ったとき、パルスが終わった最初の tick の後（線が無い）。 */
static pulse_result_t run_force_pulse(bool legacy) {
    pulse_result_t r;
    memset(&r, 0, sizeof(r));
    boot_active(2, 0, 50);
    mock_set_legacy_busy_on_same_channel(&M, legacy);
    mock_set_pc_led(&M, 2, true, false);
    fx_steps(10);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_power(&C, 2, KVM_CTRL_POWER_FORCE, NULL));
    bool changed = false;
    int guard = 0;
    while (guard++ < 2000) {
        mock_reset_calls(&M); /* 1 tick ごとに数える */
        fx_step();
        TEST_ASSERT_FALSE(fx_status().fault);
        TEST_ASSERT_FALSE(mock_violated(&M));
        if (mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE)) {
            r.active_ticks++;
            r.reads_in_pulse += reads_of(0, -100);
            r.busy_reads += reads_of(0, KVM_BOARD_ERR_BUSY);
            kvm_ctrl_status_t st = fx_status();
            r.age_at_end = st.pc_led[1].age_ms;
            if (changed && st.pc_led[1].valid && !st.pc_led[1].pwr && st.pc_led[1].hdd) r.saw_new_value = true;
            if (!changed) { /* パルスの最初の tick の後で、PC の LED を変える */
                mock_set_pc_led(&M, 2, false, true);
                changed = true;
            }
        } else if (changed) {
            break;
        }
    }
    TEST_ASSERT_TRUE(changed);
    return r;
}

void test_legacy_driver_busy_is_not_a_fault_and_the_display_resumes_after_the_pulse(void) {
    pulse_result_t r = run_force_pulse(true);
    TEST_ASSERT_TRUE(r.active_ticks > 300);
    /* 旧ドライバ: 毎 tick で再試行し（間隔を進めない）、BUSY が返る */
    /* 直前の読み出しから 50 ms 以内の tick は、まだ間隔が来ていない。その後は毎 tick */
    TEST_ASSERT_TRUE_MESSAGE(r.busy_reads + 6 >= r.active_ticks, "retried on every tick during the pulse");
    TEST_ASSERT_EQUAL_UINT(r.reads_in_pulse, r.busy_reads);
    TEST_ASSERT_FALSE_MESSAGE(r.saw_new_value, "BUSY must not update (or invalidate) the value");
    TEST_ASSERT_TRUE_MESSAGE(r.age_at_end >= 3000, "the age shows how stale the frozen value is");
    /* パルスが終わった次の tick で、すぐ読み直す（間隔を待たない）。古い値が新しくなる */
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_FALSE(st.fault);
    TEST_ASSERT_TRUE(st.pc_led[1].valid);
    TEST_ASSERT_FALSE(st.pc_led[1].pwr);
    TEST_ASSERT_TRUE(st.pc_led[1].hdd);
    TEST_ASSERT_TRUE(st.pc_led[1].age_ms <= 10);
}

void test_contract_driver_reads_during_the_pulse_without_any_busy(void) {
    pulse_result_t r = run_force_pulse(false);
    TEST_ASSERT_TRUE(r.active_ticks > 300);
    TEST_ASSERT_EQUAL_UINT(0, r.busy_reads);
    TEST_ASSERT_TRUE(r.reads_in_pulse >= r.active_ticks / 5 - 1);
    TEST_ASSERT_TRUE_MESSAGE(r.saw_new_value, "the value changes during the pulse");
    TEST_ASSERT_TRUE(r.age_at_end <= 40);
}

void test_legacy_busy_during_a_switch_button_press_is_also_harmless(void) {
    boot_active(2, 0, 10);
    mock_set_legacy_busy_on_same_channel(&M, true);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 3, NULL));
    mock_reset_calls(&M);
    fx_complete_switch(3);
    TEST_ASSERT_TRUE(reads_of(3, KVM_BOARD_ERR_BUSY) >= 1); /* ボタンを押している間 */
    TEST_ASSERT_FALSE(fx_status().fault);
    TEST_ASSERT_FALSE(mock_violated(&M));
    TEST_ASSERT_EQUAL_UINT(1, mock_calls(&M, MOCK_FN_ASSERT_LINE));
    fx_steps(3);
    TEST_ASSERT_TRUE(fx_status().pc_led[2].valid); /* 終われば読める */
}

/* ====================================================================================================
 * (e) 読めなかった・BUSY・ERR_ADDR・フォールト
 * ================================================================================================== */

void test_read_failure_invalidates_only_the_board_addr_channel_and_keeps_the_interval(void) {
    const int rets[] = {-1, -9, 5};
    for (size_t i = 0; i < sizeof(rets) / sizeof(rets[0]); i++) {
        boot_active(2, 0, 50);
        mock_set_pc_led(&M, 1, true, true);
        mock_set_pc_led(&M, 2, true, true);
        fx_steps(10);
        TEST_ASSERT_TRUE(fx_status().pc_led[1].valid);
        mock_set_read_pc_led_ret(&M, rets[i]);
        mock_reset_calls(&M);
        fx_steps(30); /* 300 ms */
        /* 失敗しても間隔は進む（毎 tick で失敗を繰り返さない） */
        TEST_ASSERT_EQUAL_UINT(6, hal_reads());
        kvm_ctrl_status_t st = fx_status();
        TEST_ASSERT_FALSE(st.fault);
        TEST_ASSERT_FALSE_MESSAGE(st.pc_led[1].valid, "a failed read invalidates the channel");
        TEST_ASSERT_TRUE_MESSAGE(st.pc_led[0].valid, "other channels are not touched");
        TEST_ASSERT_EQUAL_UINT(0, M.addr_changes);
        /* 直ったら、次の読み出しで有効に戻る */
        mock_set_read_pc_led_ret(&M, 0);
        fx_steps(6);
        st = fx_status();
        TEST_ASSERT_TRUE(st.pc_led[1].valid);
        TEST_ASSERT_TRUE(st.pc_led[1].pwr);
        TEST_ASSERT_TRUE(st.pc_led[1].hdd);
    }
}

void test_board_busy_keeps_the_old_value_without_a_fault_and_retries_every_tick(void) {
    boot_active(2, 0, 50);
    mock_set_pc_led(&M, 2, true, false);
    fx_steps(10);
    mock_set_pc_led(&M, 2, false, true);
    mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_BUSY);
    fx_steps(10); /* 最後に読めてから 50 ms 経ち、間隔が来る */
    mock_reset_calls(&M);
    fx_steps(30);
    TEST_ASSERT_EQUAL_UINT(30, hal_reads()); /* 間隔を進めないので、毎 tick */
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_FALSE(st.fault);
    TEST_ASSERT_TRUE(st.pc_led[1].valid);
    TEST_ASSERT_TRUE(st.pc_led[1].pwr); /* 古い値のまま */
    TEST_ASSERT_FALSE(st.pc_led[1].hdd);
    TEST_ASSERT_TRUE(st.pc_led[1].age_ms >= 300); /* 古さは age_ms に出る */
    /* BUSY が解ければ、次の tick ですぐ読む */
    mock_set_read_pc_led_ret(&M, 0);
    fx_step();
    st = fx_status();
    TEST_ASSERT_FALSE(st.pc_led[1].pwr);
    TEST_ASSERT_TRUE(st.pc_led[1].hdd);
    TEST_ASSERT_EQUAL_UINT32(0, st.pc_led[1].age_ms);
}

void test_addr_error_latches_the_fault_and_stops_reading(void) {
    boot_active(2, 0, 50);
    fx_steps(10);
    mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_ADDR);
    mock_reset_calls(&M);
    kvm_ctrl_result_t r = KVM_CTRL_OK;
    int guard = 0;
    while (hal_reads() == 0 && guard++ < 20) r = fx_step();
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
    TEST_ASSERT_EQUAL_MESSAGE(KVM_CTRL_ERR_FAULT, r, "the tick that hit ERR_ADDR must report the fault");
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_TRUE(st.fault);
    TEST_ASSERT_EQUAL(KVM_CTRL_FAULT_PC_LED_ADDR, st.fault_reason);
    TEST_ASSERT_TRUE(mock_calls(&M, MOCK_FN_RELEASE_ALL) >= 1);
    /* フォールト後は読まない（release_all の再試行だけ） */
    mock_reset_calls(&M);
    mock_set_read_pc_led_ret(&M, 0);
    fx_steps(50);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
    TEST_ASSERT_EQUAL_UINT(50, mock_calls(&M, MOCK_FN_RELEASE_ALL));
}

void test_addr_error_during_an_atx_pulse_releases_the_line(void) {
    boot_active(2, 0, 50);
    fx_steps(5);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_power(&C, 2, KVM_CTRL_POWER_FORCE, NULL));
    int guard = 0;
    while (!mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE) && guard++ < 100) fx_step();
    TEST_ASSERT_TRUE(mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE));
    mock_set_read_pc_led_ret(&M, KVM_BOARD_ERR_ADDR);
    guard = 0;
    kvm_ctrl_result_t r = KVM_CTRL_OK;
    while (r == KVM_CTRL_OK && guard++ < 20) r = fx_step();
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, r);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mock_active_count(&M), "the ATX line must be released at once");
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_TRUE(st.fault);
    TEST_ASSERT_EQUAL(KVM_CTRL_FAULT_PC_LED_ADDR, st.fault_reason);
    TEST_ASSERT_TRUE(st.has_last_op);
    TEST_ASSERT_EQUAL(KVM_CTRL_OP_ABORTED, st.last_op.result);
}

void test_no_read_after_another_fault_and_none_in_the_faulting_tick(void) {
    boot_active(2, 0, 10);
    mock_fail_nth(&M, MOCK_FN_READ_LED, 1);
    mock_reset_calls(&M);
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, fx_step());
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, hal_reads(), "no read in the tick that latched the fault");
    fx_steps(50);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
    TEST_ASSERT_TRUE(mock_calls(&M, MOCK_FN_RELEASE_ALL) > 0);
}

void test_no_read_when_init_failed_with_a_fault(void) {
    fx_reset(1);
    CFG.pc_led_active_poll_ms = 10;
    mock_fail_nth(&M, MOCK_FN_RELEASE_ALL, 1);
    TEST_ASSERT_EQUAL(KVM_CTRL_ERR_FAULT, fx_init());
    fx_tick(0);
    fx_steps(20);
    TEST_ASSERT_EQUAL_UINT(0, hal_reads());
}

/* ====================================================================================================
 * (g) 周期読み出しは、board_addr の番を飛ばす
 * ================================================================================================== */

void test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval(void) {
    boot_active(2, 100, 50);
    mock_reset_calls(&M);
    fx_steps(130); /* 1300 ms */
    /* 表示中の 2 は、高速（50 ms）が担当: 1300 / 50 = 26 回 */
    TEST_ASSERT_EQUAL_UINT(26, reads_of(2, 0));
    /* ほかのチャンネルは、周期（100 ms）。2 の番は飛ばす: 1 -> 3 -> 4 -> 1 */
    char seq[64];
    uint64_t at[64];
    size_t n = 0;
    for (size_t k = 0; k < M.log_len && n < 63; k++) {
        if (M.log[k].fn == MOCK_FN_READ_PC_LED && M.log[k].arg != 2) {
            seq[n] = (char)('0' + M.log[k].arg);
            at[n] = M.log[k].at_ms;
            n++;
        }
    }
    seq[n] = '\0';
    TEST_ASSERT_TRUE_MESSAGE(n >= 8, seq);
    for (size_t i = 1; i < n; i++) {
        int prev = seq[i - 1] - '0';
        int cur = seq[i] - '0';
        int want = prev == 1 ? 3 : (prev == 3 ? 4 : 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(want, cur, seq);
        /* 飛ばした番も 1 回分の間隔を使う: 1 -> 3 は 200 ms、ほかは 100 ms */
        TEST_ASSERT_EQUAL_UINT64_MESSAGE(prev == 1 ? 200 : 100, at[i] - at[i - 1], seq);
    }
    TEST_ASSERT_EQUAL_UINT(0, reads_of(2, KVM_BOARD_ERR_BUSY));
    TEST_ASSERT_FALSE(mock_violated(&M));
    /* 周期読み出しだけが A0/A1 を触る（別のチャンネルへ変えて、戻す）。高速の読み出しは触らない */
    TEST_ASSERT_EQUAL_UINT((unsigned)n * 2u, M.addr_changes);
    TEST_ASSERT_EQUAL_UINT8(2, M.addr);
}

void test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval(void) {
    fx_reset(1);
    CFG.pc_led_poll_ms = 100;
    CFG.pc_led_active_poll_ms = 50;
    mock_set_led_channel(&M, 1);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    fx_tick(0);
    /* 最初の tick: board_addr = 1 で、周期読み出しの最初の番も 1。高速の読み出しだけが読む（1 回） */
    TEST_ASSERT_EQUAL_UINT(1, hal_reads());
    TEST_ASSERT_EQUAL_UINT8(1, C.pc_led_next); /* 番は 2（添字 1）へ進んだ */
    TEST_ASSERT_TRUE(C.pc_led_polled);
    fx_steps(9); /* 10..90 ms: 周期読み出しの間隔の前。チャンネル 2 は、まだ読まない */
    TEST_ASSERT_EQUAL_UINT(0, reads_of(2, -100));
    fx_step(); /* 100 ms: 周期読み出しがチャンネル 2 を読む */
    TEST_ASSERT_EQUAL_UINT(1, reads_of(2, 0));
    TEST_ASSERT_EQUAL_UINT64(100, C.pc_led_last_ms);
}

void test_periodic_poll_skip_follows_the_new_board_addr_after_a_switch(void) {
    boot_active(2, 100, 50);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 3, NULL));
    fx_complete_switch(3);
    mock_reset_calls(&M);
    fx_steps(130);
    TEST_ASSERT_EQUAL_UINT(26, reads_of(3, 0)); /* 新しい表示中のチャンネルは、高速 */
    TEST_ASSERT_TRUE(reads_of(2, 0) >= 3);      /* 元のチャンネルは、周期読み出しに戻る */
    TEST_ASSERT_TRUE(reads_of(1, 0) >= 3);
    TEST_ASSERT_TRUE(reads_of(4, 0) >= 3);
    TEST_ASSERT_FALSE(mock_violated(&M));
}

void test_periodic_poll_skip_does_not_wait_for_idle(void) {
    boot_active(2, 100, 50);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_power(&C, 2, KVM_CTRL_POWER_FORCE, NULL));
    int guard = 0;
    while (!mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE) && guard++ < 100) fx_step();
    TEST_ASSERT_TRUE(mock_line_active(&M, KVM_BOARD_LINE_POWER_FORCE));
    /* パルス中。周期読み出しの番が board_addr（チャンネル 2 = 添字 1）になったら、読まずに進める */
    C.pc_led_next = 1;
    C.pc_led_polled = false; /* 間隔を待たずに、すぐ番が来る */
    mock_reset_calls(&M);
    fx_step();
    TEST_ASSERT_EQUAL_UINT8(2, C.pc_led_next);
    TEST_ASSERT_EQUAL_UINT64(T, C.pc_led_last_ms);
    TEST_ASSERT_TRUE(C.pc_led_polled);
    /* 次の番（チャンネル 3）は、BUSY（HAL は呼ばない）で進まない */
    C.pc_led_polled = false;
    unsigned before = reads_of(3, -100);
    fx_step();
    TEST_ASSERT_EQUAL_UINT8(2, C.pc_led_next);
    TEST_ASSERT_EQUAL_UINT(before, reads_of(3, -100));
    TEST_ASSERT_FALSE(mock_violated(&M));
}

void test_periodic_poll_does_not_skip_when_the_fast_read_is_disabled(void) {
    boot_active(2, 100, 0);
    C.pc_led_next = 1; /* チャンネル 2 の番 */
    C.pc_led_polled = false; /* 間隔を待たずに、すぐ番が来る */
    mock_reset_calls(&M);
    fx_step();
    TEST_ASSERT_EQUAL_UINT(1, reads_of(2, 0));
    TEST_ASSERT_EQUAL_UINT8(2, C.pc_led_next);
}

/* ====================================================================================================
 * (h) ATX の安全の不変条件: 高速な読み出しの有無で、assert_line / set_addr / release_* の列が変わらない
 * ================================================================================================== */

#define TR_CAP 24576
typedef struct {
    char text[TR_CAP];
    size_t len;
} rec_t;

static void rec_append(rec_t *r, const char *s) {
    size_t n = strlen(s);
    if (r->len + n + 2 >= TR_CAP) TEST_FAIL_MESSAGE("trace buffer overflow");
    memcpy(r->text + r->len, s, n);
    r->len += n;
    r->text[r->len] = '\0';
}

/* 1 tick 進めて、出力を動かす呼び出し（fx_trace）と、tick の戻り値・状態・操作の結果を記録する。記録は空にする */
static void rec_tick(rec_t *r) {
    kvm_ctrl_result_t rc = fx_step();
    const char *t = fx_trace();
    char head[32];
    kvm_ctrl_status_t st = fx_status();
    snprintf(head, sizeof(head), "|%d%d%d%d%d", (int)rc, (int)st.state, st.fault ? 1 : 0, st.has_last_op ? (int)st.last_op.result : 9, (int)st.active_channel);
    rec_append(r, head);
    if (t[0]) {
        rec_append(r, ":");
        rec_append(r, t);
    }
    M.log_len = 0;
    M.log_dropped = 0;
}

/* 決まった一連の操作（電源・リセット・強制断・切替・タイムアウトの戻し・クールダウンの拒否）を流す */
static void run_scenario(rec_t *r, uint32_t active_ms, uint32_t poll_ms, bool legacy, int inject_ret) {
    memset(r, 0, sizeof(*r));
    fx_reset(1);
    CFG.pc_led_poll_ms = poll_ms;
    CFG.pc_led_active_poll_ms = active_ms;
    mock_set_led_channel(&M, 1);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    mock_set_legacy_busy_on_same_channel(&M, legacy);
    mock_set_read_pc_led_ret(&M, inject_ret);
    for (int ch = 1; ch <= 4; ch++) mock_set_pc_led(&M, (uint8_t)ch, ch & 1, ch & 2);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    (void)fx_tick(0);
    M.log_len = 0; /* init の記録は、どちらの設定でも同じ */
    for (int i = 0; i < 3400; i++) {
        switch (i) {
            case 100: (void)kvm_ctrl_power(&C, 1, KVM_CTRL_POWER_PRESS, NULL); break;
            case 120: (void)kvm_ctrl_power(&C, 1, KVM_CTRL_POWER_RESET, NULL); break;    /* busy で拒否 */
            case 250: (void)kvm_ctrl_select(&C, 3, NULL); break;
            case 600: (void)kvm_ctrl_power(&C, 3, KVM_CTRL_POWER_RESET, NULL); break;
            case 700: (void)kvm_ctrl_power(&C, 3, KVM_CTRL_POWER_FORCE, NULL); break;   /* クールダウンで拒否 */
            case 1000: (void)kvm_ctrl_power(&C, 3, KVM_CTRL_POWER_FORCE, NULL); break;  /* 長いパルス */
            case 1500: (void)kvm_ctrl_select(&C, 2, NULL); break;                       /* LED が追従しない: タイムアウトの戻し */
            case 2400: (void)kvm_ctrl_select(&C, 4, NULL); break;
            case 2700: (void)kvm_ctrl_power(&C, 4, KVM_CTRL_POWER_PRESS, NULL); break;
            case 3000: (void)kvm_ctrl_select(&C, 1, NULL); break;
            default: break;
        }
        /* LED は、切替のボタンを押し終えたら、A0/A1 の先に追従する（1500 の切替だけは追従しない） */
        if (C.logic.state == KVM_STATE_SWITCH_WAIT_LED && !(i >= 1500 && i < 2300)) {
            mock_set_led_channel(&M, C.logic.current_outputs.a0a1_channel);
        }
        rec_tick(r);
    }
    /* 空振りでないこと: パルスと A0/A1 の変更が、複数回ある */
    unsigned s = 0, a = 0;
    for (size_t k = 0; k + 1 < r->len; k++) {
        if (r->text[k] == ' ' || r->text[k] == ':') {
            if (r->text[k + 1] == 'S') s++;
            if (r->text[k + 1] == 'a') a++;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(s >= 6, "scenario must pulse the lines several times");
    TEST_ASSERT_TRUE_MESSAGE(a >= 5, "scenario must move A0/A1 several times");
}

static rec_t REC0, REC1;

static void expect_same_trace(uint32_t active_ms, uint32_t poll_ms, bool legacy, int inject_ret) {
    run_scenario(&REC0, 0, poll_ms, false, 0);
    run_scenario(&REC1, active_ms, poll_ms, legacy, inject_ret);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(REC0.text, REC1.text, "ATX / KVM outputs and A0/A1 must not depend on the fast read");
    TEST_ASSERT_FALSE(mock_violated(&M));
}

void test_atx_outputs_do_not_depend_on_the_fast_read(void) {
    expect_same_trace(50, 0, false, 0);
    expect_same_trace(50, 100, false, 0);
    expect_same_trace(10, 100, false, 0);
    expect_same_trace(1, 0, false, 0);
    expect_same_trace(20, 0, false, 0);
    expect_same_trace(1000, 1000, false, 0);
}

void test_atx_outputs_do_not_depend_on_the_fast_read_with_a_legacy_driver_or_failures(void) {
    expect_same_trace(50, 0, true, 0);
    expect_same_trace(10, 100, true, 0);
    expect_same_trace(50, 100, false, -1);
    expect_same_trace(10, 0, false, KVM_BOARD_ERR_BUSY);
    expect_same_trace(10, 0, true, -1);
}

void test_the_scenario_itself_is_not_trivial(void) {
    run_scenario(&REC0, 50, 100, false, 0);
    TEST_ASSERT_NOT_NULL(strstr(REC0.text, "S0:")); /* 電源ボタン */
    TEST_ASSERT_NOT_NULL(strstr(REC0.text, "S2:")); /* リセット */
    TEST_ASSERT_NOT_NULL(strstr(REC0.text, "S1:")); /* 強制断 */
    TEST_ASSERT_NOT_NULL(strstr(REC0.text, "S5:")); /* KVM_3 */
    TEST_ASSERT_NOT_NULL(strstr(REC0.text, "S3:")); /* KVM_1 */
    TEST_ASSERT_NULL(strstr(REC0.text, "R@"));      /* release_all はフォールトのときだけ: 出ない */
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_default_config_has_no_active_poll);
    RUN_TEST(test_disabled_reads_nothing_when_both_intervals_are_zero);
    RUN_TEST(test_zero_active_interval_keeps_the_periodic_read_of_every_channel_including_board_addr);
    RUN_TEST(test_pc_led_enabled_follows_either_interval_and_the_hal);
    RUN_TEST(test_reads_only_the_board_addr_channel_at_the_interval);
    RUN_TEST(test_reads_each_displayed_channel_1_to_4);
    RUN_TEST(test_first_read_is_at_the_first_tick_then_one_interval_later);
    RUN_TEST(test_interval_is_counted_from_now_ms_not_from_the_tick_count);
    RUN_TEST(test_interval_of_one_reads_on_every_tick_and_a_long_interval_rarely);
    RUN_TEST(test_status_value_and_age_follow_the_reads);
    RUN_TEST(test_reads_while_an_atx_pulse_is_active);
    RUN_TEST(test_reads_while_each_atx_action_pulses);
    RUN_TEST(test_during_a_switch_the_read_follows_board_addr);
    RUN_TEST(test_reads_follow_board_addr_through_a_timeout_revert);
    RUN_TEST(test_reads_in_every_state_a_switch_or_atx_goes_through);
    RUN_TEST(test_reads_in_the_unknown_state_right_after_boot);
    RUN_TEST(test_legacy_driver_busy_is_not_a_fault_and_the_display_resumes_after_the_pulse);
    RUN_TEST(test_contract_driver_reads_during_the_pulse_without_any_busy);
    RUN_TEST(test_legacy_busy_during_a_switch_button_press_is_also_harmless);
    RUN_TEST(test_read_failure_invalidates_only_the_board_addr_channel_and_keeps_the_interval);
    RUN_TEST(test_board_busy_keeps_the_old_value_without_a_fault_and_retries_every_tick);
    RUN_TEST(test_addr_error_latches_the_fault_and_stops_reading);
    RUN_TEST(test_addr_error_during_an_atx_pulse_releases_the_line);
    RUN_TEST(test_no_read_after_another_fault_and_none_in_the_faulting_tick);
    RUN_TEST(test_no_read_when_init_failed_with_a_fault);
    RUN_TEST(test_periodic_poll_skips_the_board_addr_channel_and_advances_the_interval);
    RUN_TEST(test_periodic_first_turn_on_board_addr_is_skipped_and_uses_an_interval);
    RUN_TEST(test_periodic_poll_skip_follows_the_new_board_addr_after_a_switch);
    RUN_TEST(test_periodic_poll_skip_does_not_wait_for_idle);
    RUN_TEST(test_periodic_poll_does_not_skip_when_the_fast_read_is_disabled);
    RUN_TEST(test_atx_outputs_do_not_depend_on_the_fast_read);
    RUN_TEST(test_atx_outputs_do_not_depend_on_the_fast_read_with_a_legacy_driver_or_failures);
    RUN_TEST(test_the_scenario_itself_is_not_trivial);
    return UNITY_END();
}
