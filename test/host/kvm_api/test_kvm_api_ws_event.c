#include "../kvm_ctrl/kc_common.h"
#include "kvm_api.h"
#include <stdlib.h>

/*
 * /ws の 0x83 KVM_STATE（docs/WEB_API.md 6 章、INTERFACES.md 6.7 の 3）のエンコーダ kvm_api_encode_ws_event のテスト。
 * 期待値は、WEB_API.md の表から手で書いたバイト列（実装の対応表を使い回さない）。
 * 確かめること:
 *   - 全バイトの位置と、flags の各ビットが独立に効くこと、state / 列挙値の全対応
 *   - pc_led_valid の全条件（age_ms の 499/500/501、別チャンネルの値が混ざらない）と、invalid のとき pwr/hdd が 0
 *   - cooldown_ms の頭打ち、last_op の全 kind・result、has_last_op なし、ready = false、NULL の扱い
 *   - out の 12 バイトより前後を書かない（ガード領域）
 *   - 同じ kvm_ctrl_status_t から作る GET /api/v1/kvm/status の JSON（kvm_api_format_status）と矛盾しない
 *     （構造化した全組み合わせ + 固定シードのランダム + 実際の kvm_ctrl の状態）
 */

void setUp(void) {}
void tearDown(void) {}

#define FL_PWR    0x01u
#define FL_HDD    0x02u
#define FL_VALID  0x04u
#define FL_LOCKED 0x08u
#define FL_ANOM   0x10u
#define FL_FAULT  0x20u
#define FL_READY  0x40u

#define GUARD_PRE 24
#define GUARD_POST 28
#define GUARD_BYTE 0xA5

/* ガード領域つきで呼ぶ。out の 12 バイトの前後が変わっていないことも確かめる。戻り値は kvm_api_encode_ws_event の戻り値 */
static size_t enc(const kvm_ctrl_status_t *st, bool ready, uint8_t out12[12]) {
    uint8_t buf[GUARD_PRE + KVM_API_WS_EVENT_LEN + GUARD_POST];
    memset(buf, GUARD_BYTE, sizeof(buf));
    /* 12 バイトの領域は、書かれなかったバイトが分かるように 0xEE で埋める */
    memset(buf + GUARD_PRE, 0xEE, KVM_API_WS_EVENT_LEN);
    size_t n = kvm_api_encode_ws_event(st, ready, buf + GUARD_PRE);
    for (int i = 0; i < GUARD_PRE; i++) TEST_ASSERT_EQUAL_HEX8_MESSAGE(GUARD_BYTE, buf[i], "wrote before out");
    for (int i = 0; i < GUARD_POST; i++) TEST_ASSERT_EQUAL_HEX8_MESSAGE(GUARD_BYTE, buf[GUARD_PRE + KVM_API_WS_EVENT_LEN + i], "wrote after out[11]");
    memcpy(out12, buf + GUARD_PRE, KVM_API_WS_EVENT_LEN);
    return n;
}

static void expect_ev(const kvm_ctrl_status_t *st, bool ready, const uint8_t want[12]) {
    uint8_t got[12];
    TEST_ASSERT_EQUAL_UINT(12, (unsigned)enc(st, ready, got));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, 12);
}

/* 全部 false / 0 の idle、チャンネル 2（PC の LED は読んでいない） */
static kvm_ctrl_status_t base(void) {
    kvm_ctrl_status_t s;
    memset(&s, 0, sizeof(s));
    s.state = KVM_CTRL_STATE_IDLE;
    s.active_channel = 2;
    s.video_sync = KVM_VIDEO_SYNC_LOCKED;
    return s;
}

/* PC の LED が読めている（チャンネル 2 が pwr/hdd = 指定、age_ms = 100） */
static kvm_ctrl_status_t base_led(bool pwr, bool hdd) {
    kvm_ctrl_status_t s = base();
    s.pc_led_enabled = true;
    s.pc_led[1].valid = true;
    s.pc_led[1].pwr = pwr;
    s.pc_led[1].hdd = hdd;
    s.pc_led[1].age_ms = 100;
    return s;
}

/* ---- バイトの位置 ---- */

void test_every_byte_position(void) {
    kvm_ctrl_status_t s = base_led(true, true);
    s.state = KVM_CTRL_STATE_ATX;            /* 4 */
    s.active_channel = 2;
    s.atx_locked = true;
    s.atx_anomaly = true;
    s.fault = true;
    s.cooldown_ms = 0x1234;
    s.has_last_op = true;
    s.last_op.op_id = 0xA1B2C3D4u;
    s.last_op.kind = KVM_CTRL_OP_POWER_RESET;      /* 3 */
    s.last_op.result = KVM_CTRL_OP_ABORTED;        /* 3 */
    const uint8_t want[12] = {0x83, 4, 2, 0x7F, 0x34, 0x12, 0xD4, 0xC3, 0xB2, 0xA1, 3, 3};
    expect_ev(&s, true, want);
}

void test_all_zero_idle_status(void) {
    kvm_ctrl_status_t s = base();
    s.active_channel = 1;
    const uint8_t want[12] = {0x83, 1, 1, FL_READY, 0, 0, 0, 0, 0, 0, 0, 0};
    expect_ev(&s, true, want);
}

void test_length_constants(void) {
    TEST_ASSERT_EQUAL_INT(12, KVM_API_WS_EVENT_LEN);
    TEST_ASSERT_EQUAL_INT(500, KVM_API_WS_EVENT_STALE_MS);
}

/* ---- flags の各ビットが独立に効く ---- */

static uint8_t flags_of(const kvm_ctrl_status_t *s, bool ready) {
    uint8_t e[12];
    TEST_ASSERT_EQUAL_UINT(12, (unsigned)enc(s, ready, e));
    return e[3];
}

void test_each_flag_bit_is_independent(void) {
    kvm_ctrl_status_t s;

    s = base();
    TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));

    s = base(); s.atx_locked = true;
    TEST_ASSERT_EQUAL_HEX8(FL_READY | FL_LOCKED, flags_of(&s, true));
    s = base(); s.atx_anomaly = true;
    TEST_ASSERT_EQUAL_HEX8(FL_READY | FL_ANOM, flags_of(&s, true));
    s = base(); s.fault = true;
    TEST_ASSERT_EQUAL_HEX8(FL_READY | FL_FAULT, flags_of(&s, true));

    /* LED が読めているときの pwr / hdd / valid */
    s = base_led(false, false);
    TEST_ASSERT_EQUAL_HEX8(FL_READY | FL_VALID, flags_of(&s, true));
    s = base_led(true, false);
    TEST_ASSERT_EQUAL_HEX8(FL_READY | FL_VALID | FL_PWR, flags_of(&s, true));
    s = base_led(false, true);
    TEST_ASSERT_EQUAL_HEX8(FL_READY | FL_VALID | FL_HDD, flags_of(&s, true));
    s = base_led(true, true);
    TEST_ASSERT_EQUAL_HEX8(FL_READY | FL_VALID | FL_PWR | FL_HDD, flags_of(&s, true));

    /* LED の値が、ほかのフラグに影響しない */
    s = base_led(true, true); s.atx_locked = true; s.fault = true;
    TEST_ASSERT_EQUAL_HEX8(0x7F & ~FL_ANOM, flags_of(&s, true));
    s = base_led(true, true); s.atx_anomaly = true;
    TEST_ASSERT_EQUAL_HEX8(0x7F & ~(FL_LOCKED | FL_FAULT), flags_of(&s, true));

    /* すべて立てても bit7 は 0 */
    s = base_led(true, true); s.atx_locked = s.atx_anomaly = s.fault = true;
    TEST_ASSERT_EQUAL_HEX8(0x7F, flags_of(&s, true));
}

void test_flags_do_not_change_other_bytes(void) {
    kvm_ctrl_status_t a = base_led(false, false);
    a.cooldown_ms = 777;
    a.has_last_op = true;
    a.last_op.op_id = 99;
    a.last_op.kind = KVM_CTRL_OP_SELECT;
    a.last_op.result = KVM_CTRL_OP_COMPLETED;
    kvm_ctrl_status_t b = a;
    b.atx_locked = b.atx_anomaly = b.fault = true;
    b.pc_led[1].pwr = b.pc_led[1].hdd = true;
    uint8_t ea[12], eb[12];
    enc(&a, true, ea);
    enc(&b, true, eb);
    TEST_ASSERT_EQUAL_HEX8(0x83, ea[0]);
    for (int i = 0; i < 12; i++) {
        if (i == 3) continue;
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(ea[i], eb[i], "a flag changed a non-flags byte");
    }
    TEST_ASSERT_NOT_EQUAL(ea[3], eb[3]);
}

/* ---- state ---- */

void test_state_mapping_all_values(void) {
    static const struct { kvm_ctrl_state_t st; uint8_t want; uint8_t ch; } T[] = {
        {KVM_CTRL_STATE_UNKNOWN, 0, 0}, {KVM_CTRL_STATE_IDLE, 1, 3}, {KVM_CTRL_STATE_SWITCHING, 2, 3},
        {KVM_CTRL_STATE_TRACKING, 3, 3}, {KVM_CTRL_STATE_ATX, 4, 3},
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        kvm_ctrl_status_t s = base();
        s.state = T[i].st;
        s.active_channel = T[i].ch;
        uint8_t e[12];
        enc(&s, true, e);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(T[i].want, e[1], "state");
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(T[i].ch, e[2], "active_channel");
    }
    /* 列挙値の数値そのもの（kvm_ctrl.h の enum の順序に依存しない固定値） */
    TEST_ASSERT_EQUAL_INT(0, KVM_CTRL_STATE_UNKNOWN);
    TEST_ASSERT_EQUAL_INT(1, KVM_CTRL_STATE_IDLE);
    TEST_ASSERT_EQUAL_INT(2, KVM_CTRL_STATE_SWITCHING);
    TEST_ASSERT_EQUAL_INT(3, KVM_CTRL_STATE_TRACKING);
    TEST_ASSERT_EQUAL_INT(4, KVM_CTRL_STATE_ATX);
}

void test_state_out_of_range_is_zero(void) {
    static const int BAD[] = {5, 6, 99, 255, 256, -1, 0x7FFFFFFF};
    for (size_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) {
        kvm_ctrl_status_t s = base();
        s.state = (kvm_ctrl_state_t)BAD[i];
        uint8_t e[12];
        enc(&s, true, e);
        TEST_ASSERT_EQUAL_UINT8(0, e[1]);
        TEST_ASSERT_EQUAL_HEX8(0x83, e[0]);
        TEST_ASSERT_TRUE((e[3] & FL_READY) != 0);
    }
}

/* ---- active_channel ---- */

void test_active_channel_range(void) {
    for (int c = 0; c <= 255; c++) {
        kvm_ctrl_status_t s = base();
        s.active_channel = (uint8_t)c;
        uint8_t e[12];
        enc(&s, true, e);
        uint8_t want = (c >= 1 && c <= 4) ? (uint8_t)c : 0;
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(want, e[2], "active_channel");
        TEST_ASSERT_EQUAL_UINT8(1, e[1]);
    }
}

void test_unknown_state_forces_channel_zero_and_no_led(void) {
    /* kvm_ctrl は unknown のとき active_channel = 0 にするが、矛盾した入力でも WEB_API.md 6 章（unknown のとき 0）と
     * 状態 JSON（active_channel: null）に合わせる */
    kvm_ctrl_status_t s = base_led(true, true);
    s.state = KVM_CTRL_STATE_UNKNOWN;
    s.active_channel = 2;
    const uint8_t want[12] = {0x83, 0, 0, FL_READY, 0, 0, 0, 0, 0, 0, 0, 0};
    expect_ev(&s, true, want);
}

/* ---- pc_led_valid ---- */

void test_pc_led_valid_requires_enabled(void) {
    kvm_ctrl_status_t s = base_led(true, true);
    s.pc_led_enabled = false;
    TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));   /* pwr / hdd も 0 */
}

void test_pc_led_valid_requires_active_channel_1_to_4(void) {
    kvm_ctrl_status_t s = base_led(true, true);
    for (int i = 0; i < 4; i++) {     /* どのチャンネルにも読めている値がある */
        s.pc_led[i].valid = true; s.pc_led[i].pwr = true; s.pc_led[i].hdd = true; s.pc_led[i].age_ms = 1;
    }
    s.active_channel = 0;
    TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));
    s.active_channel = 5;
    TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));
    s.active_channel = 255;
    TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));
}

void test_pc_led_valid_requires_valid_flag_and_zeros_pwr_hdd(void) {
    kvm_ctrl_status_t s = base_led(true, true);
    s.pc_led[1].valid = false;       /* pwr / hdd / age_ms に値が残っていても 0 */
    TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));
}

void test_pc_led_age_boundary(void) {
    static const struct { uint32_t age; bool valid; } T[] = {
        {0, true}, {1, true}, {499, true}, {500, true}, {501, false}, {502, false}, {1000, false}, {0xFFFFFFFEu, false}, {UINT32_MAX, false},
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        kvm_ctrl_status_t s = base_led(true, true);
        s.pc_led[1].age_ms = T[i].age;
        uint8_t want = T[i].valid ? (uint8_t)(FL_READY | FL_VALID | FL_PWR | FL_HDD) : (uint8_t)FL_READY;
        char msg[48];
        snprintf(msg, sizeof(msg), "age_ms=%u", (unsigned)T[i].age);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(want, flags_of(&s, true), msg);
    }
}

void test_pc_led_uses_only_the_active_channel(void) {
    /* チャンネルごとに別の値。表示中のチャンネルの値だけが出る */
    for (uint8_t ch = 1; ch <= 4; ch++) {
        kvm_ctrl_status_t s = base();
        s.pc_led_enabled = true;
        s.active_channel = ch;
        for (int i = 0; i < 4; i++) {
            s.pc_led[i].valid = true;
            s.pc_led[i].age_ms = 10;
            s.pc_led[i].pwr = (i + 1 == ch) ? ((ch & 1) != 0) : ((ch & 1) == 0);   /* 他のチャンネルは逆の値 */
            s.pc_led[i].hdd = (i + 1 == ch) ? ((ch & 2) != 0) : ((ch & 2) == 0);
        }
        uint8_t want = (uint8_t)(FL_READY | FL_VALID | ((ch & 1) ? FL_PWR : 0) | ((ch & 2) ? FL_HDD : 0));
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(want, flags_of(&s, true), "active channel's LED");
    }
    /* 表示中のチャンネルが読めていなければ、ほかのチャンネルが読めていても valid にならない */
    for (uint8_t ch = 1; ch <= 4; ch++) {
        kvm_ctrl_status_t s = base();
        s.pc_led_enabled = true;
        s.active_channel = ch;
        for (int i = 0; i < 4; i++) {
            s.pc_led[i].valid = (i + 1 != ch);
            s.pc_led[i].pwr = s.pc_led[i].hdd = true;
            s.pc_led[i].age_ms = 0;
        }
        TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));
    }
    /* 表示中のチャンネルが古ければ、ほかのチャンネルが新しくても valid にならない */
    for (uint8_t ch = 1; ch <= 4; ch++) {
        kvm_ctrl_status_t s = base();
        s.pc_led_enabled = true;
        s.active_channel = ch;
        for (int i = 0; i < 4; i++) {
            s.pc_led[i].valid = true;
            s.pc_led[i].pwr = s.pc_led[i].hdd = true;
            s.pc_led[i].age_ms = (i + 1 == ch) ? 501 : 0;
        }
        TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));
    }
}

/* ---- cooldown_ms ---- */

void test_cooldown_clamp(void) {
    static const struct { uint32_t in; uint8_t lo, hi; } T[] = {
        {0, 0, 0}, {1, 1, 0}, {255, 0xFF, 0}, {256, 0, 1}, {0x1234, 0x34, 0x12}, {65534, 0xFE, 0xFF},
        {65535, 0xFF, 0xFF}, {65536, 0xFF, 0xFF}, {65537, 0xFF, 0xFF}, {0x00FF0000u, 0xFF, 0xFF}, {UINT32_MAX, 0xFF, 0xFF},
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        kvm_ctrl_status_t s = base();
        s.cooldown_ms = T[i].in;
        uint8_t e[12];
        enc(&s, true, e);
        char msg[48];
        snprintf(msg, sizeof(msg), "cooldown_ms=%u", (unsigned)T[i].in);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(T[i].lo, e[4], msg);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(T[i].hi, e[5], msg);
    }
}

/* ---- last_op ---- */

void test_last_op_all_kinds_and_results(void) {
    static const kvm_ctrl_op_kind_t K[] = {KVM_CTRL_OP_SELECT, KVM_CTRL_OP_POWER_PRESS, KVM_CTRL_OP_POWER_RESET, KVM_CTRL_OP_POWER_FORCE};
    static const uint8_t KW[] = {1, 2, 3, 4};
    static const kvm_ctrl_op_result_t R[] = {KVM_CTRL_OP_PENDING, KVM_CTRL_OP_COMPLETED, KVM_CTRL_OP_ABORTED};
    static const uint8_t RW[] = {1, 2, 3};
    for (int k = 0; k < 4; k++) {
        for (int r = 0; r < 3; r++) {
            kvm_ctrl_status_t s = base();
            s.has_last_op = true;
            s.last_op.op_id = 5;
            s.last_op.kind = K[k];
            s.last_op.result = R[r];
            s.last_op.channel = 3;
            uint8_t e[12];
            enc(&s, true, e);
            TEST_ASSERT_EQUAL_UINT8(KW[k], e[10]);
            TEST_ASSERT_EQUAL_UINT8(RW[r], e[11]);
            TEST_ASSERT_EQUAL_UINT8(5, e[6]);
        }
    }
}

void test_last_op_id_is_little_endian_u32(void) {
    static const struct { uint32_t id; uint8_t b[4]; } T[] = {
        {1, {1, 0, 0, 0}}, {0x01020304u, {4, 3, 2, 1}}, {0x000000FFu, {0xFF, 0, 0, 0}}, {0x0000FF00u, {0, 0xFF, 0, 0}},
        {0x00FF0000u, {0, 0, 0xFF, 0}}, {0xFF000000u, {0, 0, 0, 0xFF}}, {UINT32_MAX, {0xFF, 0xFF, 0xFF, 0xFF}},
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        kvm_ctrl_status_t s = base();
        s.has_last_op = true;
        s.last_op.op_id = T[i].id;
        s.last_op.kind = KVM_CTRL_OP_SELECT;
        s.last_op.result = KVM_CTRL_OP_PENDING;
        uint8_t e[12];
        enc(&s, true, e);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(T[i].b, e + 6, 4);
    }
}

void test_no_last_op_zeroes_bytes_6_to_11(void) {
    kvm_ctrl_status_t s = base();
    s.has_last_op = false;
    s.last_op.op_id = 0xFFFFFFFFu;               /* has_last_op が false なら、残っている値は出さない */
    s.last_op.kind = KVM_CTRL_OP_POWER_FORCE;
    s.last_op.result = KVM_CTRL_OP_ABORTED;
    uint8_t e[12];
    enc(&s, true, e);
    for (int i = 6; i < 12; i++) TEST_ASSERT_EQUAL_HEX8(0, e[i]);
}

void test_last_op_out_of_range_enums_are_zero(void) {
    kvm_ctrl_status_t s = base();
    s.has_last_op = true;
    s.last_op.op_id = 0x01020304u;
    s.last_op.kind = (kvm_ctrl_op_kind_t)4;
    s.last_op.result = (kvm_ctrl_op_result_t)3;
    uint8_t e[12];
    enc(&s, true, e);
    TEST_ASSERT_EQUAL_UINT8(0, e[10]);
    TEST_ASSERT_EQUAL_UINT8(0, e[11]);
    TEST_ASSERT_EQUAL_UINT8(4, e[6]);
    s.last_op.kind = (kvm_ctrl_op_kind_t)-1;
    s.last_op.result = (kvm_ctrl_op_result_t)200;
    enc(&s, true, e);
    TEST_ASSERT_EQUAL_UINT8(0, e[10]);
    TEST_ASSERT_EQUAL_UINT8(0, e[11]);
}

/* ---- ready と NULL ---- */

void test_not_ready_ignores_status_completely(void) {
    kvm_ctrl_status_t s = base_led(true, true);
    s.state = KVM_CTRL_STATE_ATX;
    s.atx_locked = s.atx_anomaly = s.fault = true;
    s.cooldown_ms = 5000;
    s.has_last_op = true;
    s.last_op.op_id = 0xFFFFFFFFu;
    s.last_op.kind = KVM_CTRL_OP_POWER_FORCE;
    s.last_op.result = KVM_CTRL_OP_ABORTED;
    const uint8_t want[12] = {0x83, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    expect_ev(&s, false, want);
}

void test_not_ready_with_null_status(void) {
    const uint8_t want[12] = {0x83, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    expect_ev(NULL, false, want);
}

void test_ready_true_with_null_status_is_the_same_as_not_ready(void) {
    const uint8_t want[12] = {0x83, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    expect_ev(NULL, true, want);
}

void test_ready_bit_follows_the_argument_only(void) {
    kvm_ctrl_status_t s = base();
    TEST_ASSERT_EQUAL_HEX8(FL_READY, flags_of(&s, true));
    TEST_ASSERT_EQUAL_HEX8(0, flags_of(&s, false));
}

void test_null_out_returns_zero_and_writes_nothing(void) {
    kvm_ctrl_status_t s = base_led(true, true);
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)kvm_api_encode_ws_event(&s, true, NULL));
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)kvm_api_encode_ws_event(&s, false, NULL));
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)kvm_api_encode_ws_event(NULL, true, NULL));
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)kvm_api_encode_ws_event(NULL, false, NULL));
}

void test_return_value_is_always_12_and_guard_is_kept(void) {
    kvm_ctrl_status_t s = base_led(true, false);
    uint8_t e[12];
    TEST_ASSERT_EQUAL_UINT(12, (unsigned)enc(&s, true, e));
    TEST_ASSERT_EQUAL_UINT(12, (unsigned)enc(&s, false, e));
    TEST_ASSERT_EQUAL_UINT(12, (unsigned)enc(NULL, true, e));
    TEST_ASSERT_EQUAL_UINT(12, (unsigned)enc(NULL, false, e));
    /* 12 バイトすべてが書かれる（0xEE が残らない） */
    for (int r = 0; r < 2; r++) {
        enc(&s, r != 0, e);
        for (int i = 0; i < 12; i++) TEST_ASSERT_NOT_EQUAL_MESSAGE(0xEE, e[i], "byte not written");
    }
}

void test_encoder_does_not_modify_status(void) {
    kvm_ctrl_status_t s = base_led(true, true);
    s.has_last_op = true;
    s.last_op.op_id = 3;
    kvm_ctrl_status_t copy = s;
    uint8_t e[12];
    enc(&s, true, e);
    TEST_ASSERT_EQUAL_MEMORY(&copy, &s, sizeof(s));
}

/* ---- GET /api/v1/kvm/status の JSON との整合 ---- */

static const char *const STATE_NAMES[] = {"unknown", "idle", "switching", "tracking", "atx"};
static const char *const KIND_NAMES[] = {"select", "power_press", "power_reset", "power_force"};
static const char *const RESULT_NAMES[] = {"pending", "completed", "aborted"};

static int name_index(const char *p, const char *const *names, size_t n) {
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(names[i]);
        if (strncmp(p, names[i], l) == 0 && p[l] == '"') return (int)i;
    }
    return -1;
}

static const char *after(const char *json, const char *key) {
    const char *p = strstr(json, key);
    TEST_ASSERT_NOT_NULL_MESSAGE(p, key);
    return p + strlen(key);
}

static int jbool(const char *p) {
    if (strncmp(p, "true", 4) == 0) return 1;
    if (strncmp(p, "false", 5) == 0) return 0;
    TEST_FAIL_MESSAGE("not a bool");
    return -1;
}

/* JSON から、WEB_API.md の対応づけどおりに 12 バイトを組み立てる（エンコーダとは独立した実装） */
static void expected_from_json(const char *json, uint8_t want[12]) {
    memset(want, 0, 12);
    want[0] = 0x83;
    want[3] = FL_READY;

    const char *p = after(json, "{\"state\":\"");
    int si = name_index(p, STATE_NAMES, 5);
    TEST_ASSERT_TRUE(si >= 0);
    want[1] = (uint8_t)si;

    p = after(json, "\"active_channel\":");
    int ch = 0;
    if (strncmp(p, "null", 4) != 0) {
        TEST_ASSERT_TRUE(p[0] >= '1' && p[0] <= '4');
        ch = p[0] - '0';
    }
    want[2] = (uint8_t)ch;

    if (jbool(after(json, "\"atx_locked\":"))) want[3] |= FL_LOCKED;
    if (jbool(after(json, "\"atx_anomaly\":"))) want[3] |= FL_ANOM;
    if (jbool(after(json, "\"fault\":"))) want[3] |= FL_FAULT;

    p = after(json, "\"cooldown_ms\":");
    unsigned long cd = strtoul(p, NULL, 10);
    if (cd > 65535ul) cd = 65535ul;
    want[4] = (uint8_t)(cd & 0xFF);
    want[5] = (uint8_t)(cd >> 8);

    p = after(json, "\"last_op\":");
    if (strncmp(p, "null", 4) != 0) {
        p = after(p, "{\"op_id\":");
        unsigned long id = strtoul(p, NULL, 10);
        want[6] = (uint8_t)(id & 0xFF);
        want[7] = (uint8_t)((id >> 8) & 0xFF);
        want[8] = (uint8_t)((id >> 16) & 0xFF);
        want[9] = (uint8_t)((id >> 24) & 0xFF);
        const char *k = after(p, "\"kind\":\"");
        int ki = name_index(k, KIND_NAMES, 4);
        TEST_ASSERT_TRUE(ki >= 0);
        want[10] = (uint8_t)(ki + 1);
        const char *r = after(p, "\"result\":\"");
        int ri = name_index(r, RESULT_NAMES, 3);
        TEST_ASSERT_TRUE(ri >= 0);
        want[11] = (uint8_t)(ri + 1);
    }

    /* pc_led: null なら valid = 0。配列なら、表示中のチャンネルの要素が、値あり（pwr が null でない）で age_ms <= 500 のとき valid */
    p = after(json, "\"pc_led\":");
    if (strncmp(p, "null", 4) != 0 && ch != 0) {
        char key[24];
        snprintf(key, sizeof(key), "{\"channel\":%d,\"pwr\":", ch);
        const char *e = after(p, key);
        if (strncmp(e, "null", 4) != 0) {
            int pwr = jbool(e);
            const char *h = after(e, ",\"hdd\":");
            int hdd = jbool(h);
            const char *a = after(h, ",\"age_ms\":");
            unsigned long age = strtoul(a, NULL, 10);
            if (age <= 500ul) {
                want[3] |= FL_VALID;
                if (pwr) want[3] |= FL_PWR;
                if (hdd) want[3] |= FL_HDD;
            }
        }
    }
}

static void check_consistent(const kvm_ctrl_status_t *s) {
    char json[KVM_API_RESPONSE_MAX];
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(0, kvm_api_format_status(s, json, sizeof(json), &len));
    uint8_t want[12], got[12];
    expected_from_json(json, want);
    TEST_ASSERT_EQUAL_UINT(12, (unsigned)enc(s, true, got));
    if (memcmp(want, got, 12) != 0) {
        printf("JSON: %s\n", json);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, 12);
    }
}

void test_consistent_with_status_json_structured(void) {
    static const kvm_ctrl_state_t STATES[] = {KVM_CTRL_STATE_UNKNOWN, KVM_CTRL_STATE_IDLE, KVM_CTRL_STATE_SWITCHING,
                                              KVM_CTRL_STATE_TRACKING, KVM_CTRL_STATE_ATX};
    static const uint32_t AGES[] = {0, 499, 500, 501, UINT32_MAX};
    unsigned cases = 0;
    for (int st = 0; st < 5; st++) {
        for (int ch = 0; ch <= 5; ch++) {
            for (int en = 0; en < 2; en++) {
                for (int valid = 0; valid < 2; valid++) {
                    for (size_t a = 0; a < sizeof(AGES) / sizeof(AGES[0]); a++) {
                        for (int bits = 0; bits < 32; bits++) {   /* pwr, hdd, atx_locked, atx_anomaly, fault */
                            kvm_ctrl_status_t s = base();
                            s.state = STATES[st];
                            s.active_channel = (uint8_t)ch;
                            s.pc_led_enabled = en != 0;
                            for (int i = 0; i < 4; i++) {
                                s.pc_led[i].valid = valid != 0;
                                s.pc_led[i].pwr = (bits & 1) != 0;
                                s.pc_led[i].hdd = (bits & 2) != 0;
                                s.pc_led[i].age_ms = AGES[a];
                            }
                            s.atx_locked = (bits & 4) != 0;
                            s.atx_anomaly = (bits & 8) != 0;
                            s.fault = (bits & 16) != 0;
                            if (ch >= 1 && ch <= 4) {            /* 別のチャンネルは、逆の値にして混ざらないことを確かめる */
                                for (int i = 0; i < 4; i++) {
                                    if (i + 1 != ch) {
                                        s.pc_led[i].pwr = !s.pc_led[i].pwr;
                                        s.pc_led[i].hdd = !s.pc_led[i].hdd;
                                        s.pc_led[i].age_ms = (AGES[a] == 0) ? UINT32_MAX : 0;
                                    }
                                }
                            }
                            check_consistent(&s);
                            cases++;
                        }
                    }
                }
            }
        }
    }
    TEST_ASSERT_TRUE(cases > 10000);
}

static uint32_t rng_state = 0x1BADB002u;
static uint32_t rnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

void test_consistent_with_status_json_random(void) {
    static const uint32_t SPECIAL[] = {0, 1, 255, 256, 499, 500, 501, 65534, 65535, 65536, 0x7FFFFFFFu, UINT32_MAX};
    for (int n = 0; n < 40000; n++) {
        kvm_ctrl_status_t s;
        memset(&s, 0, sizeof(s));
        s.state = (kvm_ctrl_state_t)(rnd() % 5);
        s.active_channel = (uint8_t)(rnd() % 6);
        s.video_sync = (kvm_video_sync_state_t)(rnd() % 3);
        s.atx_locked = rnd() & 1;
        s.atx_anomaly = rnd() & 1;
        s.fault = rnd() & 1;
        s.cooldown_ms = (rnd() & 1) ? SPECIAL[rnd() % 12] : rnd();
        s.has_last_op = rnd() & 1;
        s.last_op.op_id = (rnd() & 1) ? SPECIAL[rnd() % 12] : rnd();
        s.last_op.kind = (kvm_ctrl_op_kind_t)(rnd() % 4);
        s.last_op.result = (kvm_ctrl_op_result_t)(rnd() % 3);
        s.last_op.channel = (uint8_t)(1 + rnd() % 4);
        s.pc_led_enabled = rnd() % 4 != 0;
        for (int i = 0; i < 4; i++) {
            s.pc_led[i].valid = rnd() % 4 != 0;
            s.pc_led[i].pwr = rnd() & 1;
            s.pc_led[i].hdd = rnd() & 1;
            s.pc_led[i].age_ms = (rnd() & 1) ? SPECIAL[rnd() % 12] : rnd();
        }
        check_consistent(&s);
    }
}

/* 実際の kvm_ctrl（モック HAL）の kvm_ctrl_get_status の値で、JSON と整合し、期待のバイトになること */
static void boot_with_pc_led(uint8_t ch) {
    fx_reset(1);
    CFG.pc_led_poll_ms = 10;
    mock_set_led_channel(&M, ch);
    mock_set_sync(&M, KVM_VIDEO_SYNC_LOCKED);
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, fx_init());
    fx_tick(0);
    for (int i = 0; i < 20; i++) fx_step();   /* LED が安定し、4 チャンネルを 1 周以上読む */
}

void test_real_kvm_ctrl_status(void) {
    boot_with_pc_led(3);
    mock_set_pc_led(&M, 1, true, false);
    mock_set_pc_led(&M, 2, false, true);
    mock_set_pc_led(&M, 3, true, true);
    mock_set_pc_led(&M, 4, false, false);
    for (int i = 0; i < 8; i++) fx_step();
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_TRUE(st.pc_led_enabled);
    TEST_ASSERT_EQUAL(KVM_CTRL_STATE_IDLE, st.state);
    TEST_ASSERT_EQUAL_UINT8(3, st.active_channel);

    const uint8_t want[12] = {0x83, 1, 3, FL_READY | FL_VALID | FL_PWR | FL_HDD, 0, 0, 0, 0, 0, 0, 0, 0};
    expect_ev(&st, true, want);
    check_consistent(&st);

    /* 切替を要求して完了させる: last_op が pending -> completed で、select(1)・チャンネルは切替完了で 1 */
    uint32_t op = 0;
    TEST_ASSERT_EQUAL(KVM_CTRL_OK, kvm_ctrl_select(&C, 1, &op));
    st = fx_status();
    TEST_ASSERT_EQUAL_UINT32(1, op);
    uint8_t e[12];
    enc(&st, true, e);
    TEST_ASSERT_EQUAL_UINT8(1, e[6]);
    TEST_ASSERT_EQUAL_UINT8(1, e[10]);     /* select */
    TEST_ASSERT_EQUAL_UINT8(1, e[11]);     /* pending */
    check_consistent(&st);

    fx_step();
    st = fx_status();
    enc(&st, true, e);
    TEST_ASSERT_EQUAL_UINT8(2, e[1]);      /* switching */
    check_consistent(&st);
}

void test_real_kvm_ctrl_without_pc_led_has_no_valid_bit(void) {
    fx_boot(2);                              /* pc_led_poll_ms = 既定（読まない） */
    kvm_ctrl_status_t st = fx_status();
    TEST_ASSERT_FALSE(st.pc_led_enabled);
    const uint8_t want[12] = {0x83, 1, 2, FL_READY, 0, 0, 0, 0, 0, 0, 0, 0};
    expect_ev(&st, true, want);
    check_consistent(&st);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_every_byte_position);
    RUN_TEST(test_all_zero_idle_status);
    RUN_TEST(test_length_constants);
    RUN_TEST(test_each_flag_bit_is_independent);
    RUN_TEST(test_flags_do_not_change_other_bytes);
    RUN_TEST(test_state_mapping_all_values);
    RUN_TEST(test_state_out_of_range_is_zero);
    RUN_TEST(test_active_channel_range);
    RUN_TEST(test_unknown_state_forces_channel_zero_and_no_led);
    RUN_TEST(test_pc_led_valid_requires_enabled);
    RUN_TEST(test_pc_led_valid_requires_active_channel_1_to_4);
    RUN_TEST(test_pc_led_valid_requires_valid_flag_and_zeros_pwr_hdd);
    RUN_TEST(test_pc_led_age_boundary);
    RUN_TEST(test_pc_led_uses_only_the_active_channel);
    RUN_TEST(test_cooldown_clamp);
    RUN_TEST(test_last_op_all_kinds_and_results);
    RUN_TEST(test_last_op_id_is_little_endian_u32);
    RUN_TEST(test_no_last_op_zeroes_bytes_6_to_11);
    RUN_TEST(test_last_op_out_of_range_enums_are_zero);
    RUN_TEST(test_not_ready_ignores_status_completely);
    RUN_TEST(test_not_ready_with_null_status);
    RUN_TEST(test_ready_true_with_null_status_is_the_same_as_not_ready);
    RUN_TEST(test_ready_bit_follows_the_argument_only);
    RUN_TEST(test_null_out_returns_zero_and_writes_nothing);
    RUN_TEST(test_return_value_is_always_12_and_guard_is_kept);
    RUN_TEST(test_encoder_does_not_modify_status);
    RUN_TEST(test_consistent_with_status_json_structured);
    RUN_TEST(test_consistent_with_status_json_random);
    RUN_TEST(test_real_kvm_ctrl_status);
    RUN_TEST(test_real_kvm_ctrl_without_pc_led_has_no_valid_bit);
    return UNITY_END();
}
