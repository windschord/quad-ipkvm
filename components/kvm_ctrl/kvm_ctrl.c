#include "kvm_ctrl.h"
#include <string.h>

/* 「どの線も有効でない」を表す値（kvm_board_line_t の範囲外） */
#define NO_LINE KVM_BOARD_LINE_COUNT

/* ------------------------------------------------------------------------------------------------
 * 設定
 * ---------------------------------------------------------------------------------------------- */

void kvm_ctrl_config_default(kvm_ctrl_config_t *config) {
    if (!config) return;
    kvm_logic_config_default(&config->logic);
    /* すべて既定の上限（kvm_logic_config_default = KVM_ATX_HARD_MAX_*）以下 */
    config->press_ms = 200;              /* TODO(hw-verify): 電源ボタンの短押し（上限 500） */
    config->reset_ms = 100;              /* TODO(hw-verify): リセットボタン（上限 200） */
    config->force_ms = 4500;             /* TODO(hw-verify): 強制断の長押し（上限 5000） */
    config->atx_min_interval_ms = 2000;  /* TODO(hw-verify): ソフトのクールダウン。保守的な値 */
    config->assert_margin_ms = 100;      /* TODO(hw-verify): tick の周期（既定 20ms）より十分に大きく */
    config->pc_led_poll_ms = 0;          /* PC の LED は読まない（kvm_service が Kconfig の値で有効にする） */
    config->pc_led_active_poll_ms = 0;   /* 表示中の PC の LED の高速読み出しも無効（同上。INTERFACES.md 6.7） */
}

/* ------------------------------------------------------------------------------------------------
 * 内部
 * ---------------------------------------------------------------------------------------------- */

uint8_t kvm_ctrl_led_mask_to_raw(uint8_t mask) {
    mask &= 0x0F;
    switch (mask) {
        case 0x00: return 0;
        case 0x01: return 1;
        case 0x02: return 2;
        case 0x04: return 3;
        case 0x08: return 4;
        default:   return 0xFF; /* 複数点灯 */
    }
}

/* フォールトの印だけを付ける（HAL は呼ばない）。最初の原因を保持する。受理中の操作は中断扱い。 */
static void set_fault(kvm_ctrl_t *c, kvm_ctrl_fault_t reason) {
    if (!c->fault) {
        c->fault = true;
        c->fault_reason = reason;
    }
    c->asserted = NO_LINE;
    if (c->has_last_op && c->last_op.result == KVM_CTRL_OP_PENDING) {
        c->last_op.result = KVM_CTRL_OP_ABORTED;
    }
}

/* 即座に release_all してから、フォールトをラッチする。release_all の失敗は、後続の tick で再試行する。 */
static void fault_and_release(kvm_ctrl_t *c, kvm_ctrl_fault_t reason) {
    (void)c->hal.release_all(c->hal.ctx);
    set_fault(c, reason);
}

/* 切替で押すボタンの線。channel は 1..4（呼び出し側が検査済み）。KVM_BOARD_LINE_KVM（非推奨）は使わない。 */
static kvm_board_line_t kvm_line_for_channel(uint8_t channel) {
    return (kvm_board_line_t)((int)KVM_BOARD_LINE_KVM_1 + (int)channel - 1);
}

static kvm_ctrl_result_t poll_pc_led(kvm_ctrl_t *c);
static kvm_ctrl_result_t poll_pc_led_active(kvm_ctrl_t *c);

/* 受理中（pending）の操作があるか */
static bool op_pending(const kvm_ctrl_t *c) {
    return c->has_last_op && c->last_op.result == KVM_CTRL_OP_PENDING;
}

/* 受理中（pending）の操作に対応する線。無ければ NO_LINE。
 * 切替は、押す先のチャンネル（kvm_logic の出力の a0a1_channel。1..4 は呼び出し側が検査済み）から決める。
 * last_op.channel（SELECT の目標）は使わず、kvm_logic の出力に従う。現在の kvm_logic は、切替のパルスの間
 * a0a1_channel = 目標なので同じ値になる（タイムアウト後の戻しは、A0/A1 を戻すだけで、ボタンは押さない）。 */
static kvm_board_line_t pending_line(const kvm_ctrl_t *c, const kvm_logic_outputs_t *out) {
    if (!op_pending(c)) return NO_LINE;
    switch (c->last_op.kind) {
        case KVM_CTRL_OP_SELECT:      return kvm_line_for_channel(out->a0a1_channel);
        case KVM_CTRL_OP_POWER_PRESS: return KVM_BOARD_LINE_POWER;
        case KVM_CTRL_OP_POWER_RESET: return KVM_BOARD_LINE_RESET;
        case KVM_CTRL_OP_POWER_FORCE: return KVM_BOARD_LINE_POWER_FORCE;
        default:                      return NO_LINE;
    }
}

/* assert_line に渡す max_ms: そのパルスの長さ + 余裕。ATX は kvm_logic のハード上限を超えない（ボードの上限の前の防御）。 */
static uint32_t line_max_ms(const kvm_ctrl_t *c, kvm_board_line_t line) {
    uint64_t pulse = 0;
    uint64_t cap = UINT32_MAX;
    switch (line) {
        case KVM_BOARD_LINE_POWER:       pulse = c->config.press_ms; cap = KVM_ATX_HARD_MAX_POWER_MS; break;
        case KVM_BOARD_LINE_POWER_FORCE: pulse = c->config.force_ms; cap = KVM_ATX_HARD_MAX_FORCE_MS; break;
        case KVM_BOARD_LINE_RESET:       pulse = c->config.reset_ms; cap = KVM_ATX_HARD_MAX_RESET_MS; break;
        case KVM_BOARD_LINE_KVM_1:
        case KVM_BOARD_LINE_KVM_2:
        case KVM_BOARD_LINE_KVM_3:
        case KVM_BOARD_LINE_KVM_4:       pulse = c->config.logic.switch_kvm_pulse_time_ms; break;
        default: break;
    }
    uint64_t sum = pulse + c->config.assert_margin_ms;
    if (sum > cap) sum = cap;
    return (uint32_t)sum;
}

/*
 * kvm_logic の出力を HAL に適用する。安全な順序:
 *   1. 無効にすべき線を release_line
 *   2. A0/A1 が変わるなら、全線が High のときだけ set_addr（同じ tick で線を有効にもしない）
 *   3. 新たに有効にする線を assert_line
 * 失敗（HAL の < 0、または kvm_logic の出力の不整合）は、release_all してフォールトをラッチし、false を返す。
 */
static bool apply_outputs(kvm_ctrl_t *c, const kvm_logic_outputs_t *out) {
    int low = (out->e_power_low ? 1 : 0) + (out->e_reset_low ? 1 : 0) + (out->e_kvm_low ? 1 : 0);
    if (low > 1) {
        fault_and_release(c, KVM_CTRL_FAULT_LOGIC_OUTPUT);
        return false;
    }
    if (out->a0a1_channel < 1 || out->a0a1_channel > 4) {
        fault_and_release(c, KVM_CTRL_FAULT_LOGIC_OUTPUT);
        return false;
    }

    /* 有効にすべき線。対応する受理済みの操作が無いのに Ē を Low にする出力は、不整合として扱う */
    kvm_board_line_t expect = pending_line(c, out);
    kvm_board_line_t want = NO_LINE;
    bool consistent = true;
    if (out->e_kvm_low) {
        /* 押すボタンは、押す先のチャンネル（a0a1_channel）の KVM_n。pending の切替がなければ不整合 */
        want = kvm_line_for_channel(out->a0a1_channel);
        consistent = (expect == want);
    } else if (out->e_reset_low) {
        want = KVM_BOARD_LINE_RESET;
        consistent = (expect == KVM_BOARD_LINE_RESET);
    } else if (out->e_power_low) {
        want = expect;
        consistent = (expect == KVM_BOARD_LINE_POWER || expect == KVM_BOARD_LINE_POWER_FORCE);
    }
    if (!consistent) {
        fault_and_release(c, KVM_CTRL_FAULT_LOGIC_OUTPUT);
        return false;
    }

    /* 1. 無効にすべき線 */
    if (c->asserted != NO_LINE && c->asserted != want) {
        if (c->hal.release_line(c->hal.ctx, c->asserted) < 0) {
            fault_and_release(c, KVM_CTRL_FAULT_RELEASE_LINE);
            return false;
        }
        c->asserted = NO_LINE;
    }

    /* 2. A0/A1。全線 High のときだけ。同じ tick で線を有効にしない（セットアップ時間は kvm_logic が守る） */
    if (out->a0a1_channel != c->board_addr) {
        if (c->asserted != NO_LINE || want != NO_LINE) {
            fault_and_release(c, KVM_CTRL_FAULT_LOGIC_OUTPUT);
            return false;
        }
        if (c->hal.set_addr(c->hal.ctx, out->a0a1_channel) < 0) {
            fault_and_release(c, KVM_CTRL_FAULT_SET_ADDR);
            return false;
        }
        c->board_addr = out->a0a1_channel;
    }

    /* 3. 新たに有効にする線 */
    if (want != NO_LINE && c->asserted != want) {
        if (c->hal.assert_line(c->hal.ctx, want, line_max_ms(c, want)) < 0) {
            fault_and_release(c, KVM_CTRL_FAULT_ASSERT_LINE);
            return false;
        }
        c->asserted = want;
    }
    return true;
}

/* kvm_logic の状態遷移から、受理中の操作の結果を決める */
static void update_op(kvm_ctrl_t *c, const kvm_logic_outputs_t *out) {
    if (!c->has_last_op || c->last_op.result != KVM_CTRL_OP_PENDING) return;

    if (c->last_op.kind == KVM_CTRL_OP_SELECT) {
        /* 切替: idle に戻り、active == 目標なら完了、それ以外（タイムアウト・手動切替に追い越された）は中断 */
        if (c->logic.state == KVM_STATE_IDLE) {
            c->last_op.result = (out->active_channel == c->last_op.channel) ? KVM_CTRL_OP_COMPLETED
                                                                           : KVM_CTRL_OP_ABORTED;
        }
        return;
    }

    /* ATX: パルスの準備中・パルス中は実行中。idle に戻り atx_anomaly なしなら完了、それ以外（中断）は中断 */
    if (c->logic.state == KVM_STATE_ATX_WAIT_SETUP || c->logic.state == KVM_STATE_ATX_PULSE) return;
    c->last_op.result = (c->logic.state == KVM_STATE_IDLE && !out->atx_anomaly_detected) ? KVM_CTRL_OP_COMPLETED
                                                                                         : KVM_CTRL_OP_ABORTED;
    /* クールダウンは、操作が終わった（完了または中断した）この tick から数える */
    c->atx_last_ms = c->now_ms;
    c->atx_cooldown_armed = true;
}

static void record_op(kvm_ctrl_t *c, kvm_ctrl_op_kind_t kind, uint8_t channel, uint32_t *op_id) {
    c->last_op.op_id = c->next_op_id++;
    c->last_op.kind = kind;
    c->last_op.channel = channel;
    c->last_op.result = KVM_CTRL_OP_PENDING;
    c->has_last_op = true;
    if (op_id) *op_id = c->last_op.op_id;
}

static kvm_ctrl_result_t map_logic_result(kvm_result_t r) {
    switch (r) {
        case KVM_RESULT_OK:                     return KVM_CTRL_OK;
        case KVM_RESULT_ERR_CHANNEL_MISMATCH:   return KVM_CTRL_ERR_CHANNEL_MISMATCH;
        case KVM_RESULT_ERR_LOCKED:             return KVM_CTRL_ERR_ATX_LOCKED;
        case KVM_RESULT_ERR_UNKNOWN_STATE:      return KVM_CTRL_ERR_UNKNOWN_STATE;
        case KVM_RESULT_ERR_SWITCHING:          return KVM_CTRL_ERR_BUSY;
        case KVM_RESULT_ERR_INVALID_PARAM:      return KVM_CTRL_ERR_INVALID_PARAM;
        default:                                return KVM_CTRL_ERR_INVALID_PARAM;
    }
}

/* クールダウンの残り(ms)。起点は「ATX 操作が終わった時刻」（完了でも中断でも）。操作が実行中の間は数えない
 * （その間は busy で拒否される）。直近の tick の時刻で数える（now_ms は単調なので、引き算は負にならない） */
static uint32_t cooldown_remaining(const kvm_ctrl_t *c) {
    if (!c->atx_cooldown_armed || c->config.atx_min_interval_ms == 0) return 0;
    uint64_t elapsed = c->now_ms - c->atx_last_ms;
    if (elapsed >= c->config.atx_min_interval_ms) return 0;
    return (uint32_t)(c->config.atx_min_interval_ms - elapsed);
}

/* ------------------------------------------------------------------------------------------------
 * API
 * ---------------------------------------------------------------------------------------------- */

kvm_ctrl_result_t kvm_ctrl_init(kvm_ctrl_t *c, const kvm_ctrl_config_t *config, const kvm_board_hal_t *hal) {
    if (!c) return KVM_CTRL_ERR_INVALID_PARAM;
    memset(c, 0, sizeof(*c));
    c->asserted = NO_LINE;
    if (!config || !hal) return KVM_CTRL_ERR_INVALID_PARAM;
    if (!hal->set_addr || !hal->assert_line || !hal->release_line || !hal->release_all ||
        !hal->read_led_mask || !hal->video_sync) {
        return KVM_CTRL_ERR_INVALID_PARAM;
    }

    /* 設定の検証。kvm_logic_init が logic の設定を検証し、ハード上限へクランプする */
    if (kvm_logic_init(&c->logic, &config->logic) != KVM_RESULT_OK) {
        memset(c, 0, sizeof(*c));
        c->asserted = NO_LINE;
        return KVM_CTRL_ERR_INVALID_PARAM;
    }
    if (config->press_ms == 0 || config->press_ms > c->logic.config.max_power_pulse_ms ||
        config->reset_ms == 0 || config->reset_ms > c->logic.config.max_reset_pulse_ms ||
        config->force_ms == 0 || config->force_ms > c->logic.config.max_force_power_pulse_ms ||
        config->assert_margin_ms == 0) {
        memset(c, 0, sizeof(*c));
        c->asserted = NO_LINE;
        return KVM_CTRL_ERR_INVALID_PARAM;
    }

    c->config = *config;
    c->hal = *hal;
    c->last_sync = KVM_VIDEO_SYNC_UNKNOWN;
    c->next_op_id = 1;
    c->initialized = true;

    /* ① release_all。失敗したら（全線 High を確認できないので）set_addr は呼ばずにフォールトで始まる */
    if (c->hal.release_all(c->hal.ctx) < 0) {
        set_fault(c, KVM_CTRL_FAULT_INIT);
        return KVM_CTRL_ERR_FAULT;
    }

    /* ② 全線 High のまま、kvm_logic の初期出力のアドレスを必ず設定する（差分適用では設定されないため） */
    uint8_t initial = c->logic.current_outputs.a0a1_channel;
    if (c->hal.set_addr(c->hal.ctx, initial) < 0) {
        fault_and_release(c, KVM_CTRL_FAULT_INIT);
        return KVM_CTRL_ERR_FAULT;
    }
    c->board_addr = initial;
    return KVM_CTRL_OK;
}

kvm_ctrl_result_t kvm_ctrl_tick(kvm_ctrl_t *c, uint64_t now_ms) {
    if (!c || !c->initialized) return KVM_CTRL_ERR_NOT_READY;

    if (c->fault) {
        /* ラッチ後は kvm_logic_step の出力を適用しない。release_all の再試行だけを続ける */
        (void)c->hal.release_all(c->hal.ctx);
        return KVM_CTRL_ERR_FAULT;
    }

    if (c->ticked && now_ms < c->now_ms) {
        fault_and_release(c, KVM_CTRL_FAULT_TIME_REWIND);
        return KVM_CTRL_ERR_FAULT;
    }
    c->now_ms = now_ms;
    c->ticked = true;

    uint8_t mask = 0;
    if (c->hal.read_led_mask(c->hal.ctx, &mask) < 0) {
        fault_and_release(c, KVM_CTRL_FAULT_READ_LED);
        return KVM_CTRL_ERR_FAULT;
    }
    kvm_video_sync_state_t sync = c->hal.video_sync(c->hal.ctx);
    if (sync != KVM_VIDEO_SYNC_NO_SIGNAL && sync != KVM_VIDEO_SYNC_LOCKED) sync = KVM_VIDEO_SYNC_UNKNOWN;
    c->last_sync = sync;

    kvm_logic_inputs_t in;
    in.led_raw_state = kvm_ctrl_led_mask_to_raw(mask);
    in.video_sync = sync;
    kvm_logic_outputs_t out;
    kvm_logic_step(&c->logic, &in, now_ms, &out);

    if (!apply_outputs(c, &out)) return KVM_CTRL_ERR_FAULT;
    update_op(c, &out);

    /* 表示中の PC（A0/A1 = board_addr）の LED の高速読み出し。出力の適用の後（この tick の board_addr が決まった後）。
     * A0/A1 を変えないので、kvm_logic の状態・pending の操作・有効な線に関係なく読む（INTERFACES.md 6.7） */
    if (poll_pc_led_active(c) == KVM_CTRL_ERR_FAULT) return KVM_CTRL_ERR_FAULT;
    /* PC の LED の周期読み出し。出力の適用と操作の更新が終わった後（IDLE で、線が有効でなく、pending もないときだけ読める） */
    if (poll_pc_led(c) == KVM_CTRL_ERR_FAULT) return KVM_CTRL_ERR_FAULT;
    return KVM_CTRL_OK;
}

kvm_ctrl_result_t kvm_ctrl_select(kvm_ctrl_t *c, uint8_t channel, uint32_t *op_id) {
    if (op_id) *op_id = 0;
    if (!c) return KVM_CTRL_ERR_INVALID_PARAM;
    if (!c->initialized) return KVM_CTRL_ERR_NOT_READY;
    if (channel < 1 || channel > 4) return KVM_CTRL_ERR_INVALID_PARAM;
    if (c->fault) return KVM_CTRL_ERR_FAULT;
    /* kvm_logic は unknown での切替要求を SWITCHING で返すので、先に区別する */
    if (c->logic.state == KVM_STATE_UNKNOWN) return KVM_CTRL_ERR_UNKNOWN_STATE;
    if (c->logic.state == KVM_STATE_IDLE && c->logic.current_outputs.active_channel == channel) {
        return KVM_CTRL_ALREADY_SELECTED;
    }

    kvm_result_t r = kvm_logic_request_switch(&c->logic, channel);
    if (r != KVM_RESULT_OK) return map_logic_result(r);

    record_op(c, KVM_CTRL_OP_SELECT, channel, op_id);
    return KVM_CTRL_OK;
}

kvm_ctrl_result_t kvm_ctrl_power(kvm_ctrl_t *c, uint8_t channel, kvm_ctrl_power_action_t action, uint32_t *op_id) {
    if (op_id) *op_id = 0;
    if (!c) return KVM_CTRL_ERR_INVALID_PARAM;
    if (!c->initialized) return KVM_CTRL_ERR_NOT_READY;
    if (channel < 1 || channel > 4) return KVM_CTRL_ERR_INVALID_PARAM;

    kvm_atx_target_t target;
    kvm_ctrl_op_kind_t kind;
    uint32_t pulse_ms;
    switch (action) {
        case KVM_CTRL_POWER_PRESS:
            target = KVM_ATX_TARGET_POWER;       kind = KVM_CTRL_OP_POWER_PRESS; pulse_ms = c->config.press_ms; break;
        case KVM_CTRL_POWER_RESET:
            target = KVM_ATX_TARGET_RESET;       kind = KVM_CTRL_OP_POWER_RESET; pulse_ms = c->config.reset_ms; break;
        case KVM_CTRL_POWER_FORCE:
            target = KVM_ATX_TARGET_POWER_FORCE; kind = KVM_CTRL_OP_POWER_FORCE; pulse_ms = c->config.force_ms; break;
        default:
            return KVM_CTRL_ERR_INVALID_PARAM;
    }

    if (c->fault) return KVM_CTRL_ERR_FAULT;

    /* 判定は kvm_logic の中（unknown -> busy -> channel_mismatch -> atx_locked）。クールダウンは、その後。
     * クールダウンで拒否するときに kvm_logic の状態を進めないよう、コピーで試して、受理するときだけ反映する
     * （同じ関数・同じ状態で判定するので、確認と実行の間に競合しない）。 */
    kvm_logic_t trial = c->logic;
    kvm_result_t r = kvm_logic_request_atx(&trial, channel, target, pulse_ms);
    if (r != KVM_RESULT_OK) return map_logic_result(r);
    if (cooldown_remaining(c) > 0) return KVM_CTRL_ERR_COOLDOWN;

    c->logic = trial;
    c->atx_cooldown_armed = false; /* 実行中は数えない。操作が終わった tick（update_op）で数え始める */
    record_op(c, kind, channel, op_id);
    return KVM_CTRL_OK;
}

/*
 * HAL の read_pc_led を呼んで、戻り値を kvm_ctrl_result_t に対応づける。呼んでよい条件は、呼び出し側が確かめる:
 *   - kvm_ctrl_read_pc_led: IDLE で、線が有効でなく、pending の操作がないとき（別のチャンネルへ A0/A1 を変えうるため）。
 *   - poll_pc_led_active: board_addr のチャンネルを読むとき（A0/A1 を変えないので、状態に関係なく。INTERFACES.md 6.7）。
 * OK 以外のとき *pwr / *hdd は変えない。
 */
static kvm_ctrl_result_t hal_read_pc_led(kvm_ctrl_t *c, uint8_t channel, bool *pwr, bool *hdd) {
    bool p = false;
    bool h = false;
    int r = c->hal.read_pc_led(c->hal.ctx, channel, &p, &h);
    /* board_addr は変えない（ボードが、成功でも失敗でも A0/A1 を元に戻す契約。INTERFACES.md 6.6） */
    if (r == 0) {
        *pwr = p;
        *hdd = h;
        return KVM_CTRL_OK;
    }
    if (r == KVM_BOARD_ERR_BUSY) return KVM_CTRL_ERR_BUSY; /* 今回の更新を飛ばすだけ。フォールトにしない */
    if (r == KVM_BOARD_ERR_ADDR) {
        /* A0/A1 を戻せなかった: ATX が別のチャンネルに届きうる。フォールト */
        fault_and_release(c, KVM_CTRL_FAULT_PC_LED_ADDR);
        return KVM_CTRL_ERR_FAULT;
    }
    return KVM_CTRL_ERR_READ_FAILED; /* -1（読めない）、その他の負、契約外の正。フォールトにしない。値は返さない */
}

kvm_ctrl_result_t kvm_ctrl_read_pc_led(kvm_ctrl_t *c, uint8_t channel, bool *pwr, bool *hdd) {
    if (pwr) *pwr = false;
    if (hdd) *hdd = false;
    if (!c) return KVM_CTRL_ERR_INVALID_PARAM;
    if (!c->initialized) return KVM_CTRL_ERR_NOT_READY;
    if (!pwr || !hdd || channel < 1 || channel > 4) return KVM_CTRL_ERR_INVALID_PARAM;
    if (!c->hal.read_pc_led) return KVM_CTRL_ERR_NOT_SUPPORTED;
    if (c->fault) return KVM_CTRL_ERR_FAULT;

    /* A0/A1 は ATX の 74HC139 と共通。kvm_logic が A0/A1 を設定してセットアップを待つ間（IDLE でない間）、
     * 線が有効な間、pending の操作がある間に読むと、別のチャンネルの PC の電源を押しかねない。HAL は呼ばない。 */
    if (c->logic.state != KVM_STATE_IDLE || c->asserted != NO_LINE || op_pending(c)) return KVM_CTRL_ERR_BUSY;

    return hal_read_pc_led(c, channel, pwr, hdd);
}

/*
 * 表示中の PC（A0/A1 = board_addr）の LED の高速読み出し（tick の中。config.pc_led_active_poll_ms。INTERFACES.md 6.7）。
 * A0/A1 は、ATX の 74HC139 がすでにそのチャンネルを向いている。ボードは、同じアドレスなら A0/A1 に触れず、線が有効でも読む
 * ので、kvm_logic の状態・pending の操作・有効な線に関係なく読む（ATX の出力と A0/A1 の適用順には、一切手を入れない）。
 *   - 読めた（OK）: そのチャンネルの値と時刻を保存し、間隔を進める。
 *   - BUSY（旧ドライバは、同じチャンネルでも線が有効なら BUSY を返す）: 読めなかっただけ。値を更新せず（古い値は age_ms で
 *     分かる）、フォールトにしない。間隔は進めず、次の tick で再試行する（BUSY は A0/A1 に触れずに返る）。
 *   - 読めなかった（READ_FAILED）: そのチャンネルの値を無効にして、間隔を進める（毎 tick で失敗を繰り返さない）。
 *   - フォールト（ERR_ADDR）: hal_read_pc_led が release_all してラッチ済み。ERR_FAULT を返す。
 * 呼ぶのは、tick のフォールト検査の後（フォールト中は読まない）。HAL が NULL・間隔が 0・board_addr が 1..4 でないときは、何もしない。
 */
static kvm_ctrl_result_t poll_pc_led_active(kvm_ctrl_t *c) {
    if (!c->hal.read_pc_led || c->config.pc_led_active_poll_ms == 0) return KVM_CTRL_OK;
    if (c->board_addr < 1 || c->board_addr > 4) return KVM_CTRL_OK;
    if (c->pc_led_active_polled && (c->now_ms - c->pc_led_active_last_ms) < c->config.pc_led_active_poll_ms) return KVM_CTRL_OK;

    uint8_t idx = (uint8_t)(c->board_addr - 1u);
    bool p = false;
    bool h = false;
    kvm_ctrl_result_t r = hal_read_pc_led(c, c->board_addr, &p, &h);
    if (r == KVM_CTRL_OK) {
        c->pc_led[idx].valid = true;
        c->pc_led[idx].pwr = p;
        c->pc_led[idx].hdd = h;
        c->pc_led[idx].read_ms = c->now_ms;
    } else if (r == KVM_CTRL_ERR_READ_FAILED) {
        c->pc_led[idx].valid = false;
    } else {
        return r == KVM_CTRL_ERR_FAULT ? KVM_CTRL_ERR_FAULT : KVM_CTRL_OK; /* BUSY: 読めなかっただけ。間隔は進めない */
    }
    c->pc_led_active_last_ms = c->now_ms;
    c->pc_led_active_polled = true;
    return KVM_CTRL_OK;
}

/*
 * PC の LED の周期読み出し（tick の末尾から呼ぶ）。pc_led_poll_ms ごとに、チャンネル 1→2→3→4 の順に 1 チャンネルずつ。
 *   - 読めた（OK）: 値と時刻を保存し、次のチャンネルへ。
 *   - BUSY（IDLE でない、線が有効、pending の操作がある、またはボードが BUSY）: HAL を呼ばない（またはボードが拒否）。
 *     間隔も次のチャンネルも進めず、次の tick で再試行する（ATX の操作が終わるまで待つだけ）。
 *   - 読めなかった（READ_FAILED）: そのチャンネルの値を無効にして、次のチャンネルへ（毎 tick で失敗を繰り返さない）。
 *   - フォールト（A0/A1 を戻せなかった）: kvm_ctrl_read_pc_led が release_all してラッチ済み。ERR_FAULT を返す。
 *   - 未対応（NOT_SUPPORTED）など: 何もしない。
 *   - 表示中の PC（board_addr のチャンネル）の番: pc_led_active_poll_ms が 1 以上なら、高速の読み出し（poll_pc_led_active）が
 *     担当するので、読まずに次のチャンネルへ進める（間隔も進める）。
 */
static kvm_ctrl_result_t poll_pc_led(kvm_ctrl_t *c) {
    if (!c->hal.read_pc_led || c->config.pc_led_poll_ms == 0) return KVM_CTRL_OK;
    if (c->pc_led_polled && (c->now_ms - c->pc_led_last_ms) < c->config.pc_led_poll_ms) return KVM_CTRL_OK;

    uint8_t idx = c->pc_led_next;
    if (c->config.pc_led_active_poll_ms != 0 && c->board_addr == (uint8_t)(idx + 1u)) {
        /* 表示中の PC（board_addr）は、高速の読み出し（poll_pc_led_active）が担当する。ここでは読まず、次のチャンネルへ進める
         * （間隔も進める。IDLE でなくても進める: 次のチャンネルは、次の間隔で読む） */
        c->pc_led_next = (uint8_t)((idx + 1u) % 4u);
        c->pc_led_last_ms = c->now_ms;
        c->pc_led_polled = true;
        return KVM_CTRL_OK;
    }
    bool p = false;
    bool h = false;
    kvm_ctrl_result_t r = kvm_ctrl_read_pc_led(c, (uint8_t)(idx + 1u), &p, &h);
    if (r == KVM_CTRL_OK) {
        c->pc_led[idx].valid = true;
        c->pc_led[idx].pwr = p;
        c->pc_led[idx].hdd = h;
        c->pc_led[idx].read_ms = c->now_ms;
    } else if (r == KVM_CTRL_ERR_READ_FAILED) {
        c->pc_led[idx].valid = false;
    } else {
        return r == KVM_CTRL_ERR_FAULT ? KVM_CTRL_ERR_FAULT : KVM_CTRL_OK; /* BUSY / 未対応: 進めない */
    }
    c->pc_led_next = (uint8_t)((idx + 1u) % 4u);
    c->pc_led_last_ms = c->now_ms;
    c->pc_led_polled = true;
    return KVM_CTRL_OK;
}

static kvm_ctrl_state_t map_state(kvm_logic_state_t s) {
    switch (s) {
        case KVM_STATE_IDLE:
            return KVM_CTRL_STATE_IDLE;
        case KVM_STATE_SWITCH_WAIT_SETUP:
        case KVM_STATE_SWITCH_PULSE:
        case KVM_STATE_SWITCH_WAIT_LED:
        case KVM_STATE_SWITCH_WAIT_VIDEO:
        case KVM_STATE_SWITCH_REVERT_SETUP:
            return KVM_CTRL_STATE_SWITCHING;
        case KVM_STATE_MANUAL_TRACK_WAIT_LED:
        case KVM_STATE_MANUAL_TRACK_WAIT_VIDEO:
            return KVM_CTRL_STATE_TRACKING;
        case KVM_STATE_ATX_WAIT_SETUP:
        case KVM_STATE_ATX_PULSE:
            return KVM_CTRL_STATE_ATX;
        case KVM_STATE_UNKNOWN:
        default:
            return KVM_CTRL_STATE_UNKNOWN;
    }
}

kvm_ctrl_result_t kvm_ctrl_get_status(const kvm_ctrl_t *c, kvm_ctrl_status_t *status) {
    if (!c || !c->initialized) return KVM_CTRL_ERR_NOT_READY;
    if (!status) return KVM_CTRL_ERR_INVALID_PARAM;

    status->state = map_state(c->logic.state);
    status->active_channel = (status->state == KVM_CTRL_STATE_UNKNOWN) ? 0 : c->logic.current_outputs.active_channel;
    status->video_sync = c->last_sync;
    status->atx_locked = c->logic.current_outputs.atx_locked;
    status->atx_anomaly = c->logic.current_outputs.atx_anomaly_detected;
    status->fault = c->fault;
    status->fault_reason = c->fault_reason;
    status->cooldown_ms = cooldown_remaining(c);
    status->has_last_op = c->has_last_op;
    if (c->has_last_op) {
        status->last_op = c->last_op;
    } else {
        memset(&status->last_op, 0, sizeof(status->last_op));
    }

    status->pc_led_enabled = (c->hal.read_pc_led != NULL &&
                              (c->config.pc_led_poll_ms != 0 || c->config.pc_led_active_poll_ms != 0));
    for (int i = 0; i < 4; i++) {
        kvm_ctrl_pc_led_t *o = &status->pc_led[i];
        memset(o, 0, sizeof(*o));
        if (!status->pc_led_enabled || !c->pc_led[i].valid) continue;
        uint64_t age = c->now_ms - c->pc_led[i].read_ms; /* now_ms は単調。read_ms <= now_ms */
        o->valid = true;
        o->pwr = c->pc_led[i].pwr;
        o->hdd = c->pc_led[i].hdd;
        o->age_ms = (age > UINT32_MAX) ? UINT32_MAX : (uint32_t)age;
    }
    return KVM_CTRL_OK;
}
