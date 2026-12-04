/*
 * kvm_api_ws_event: /ws の 0x83 KVM_STATE（12 バイト）のエンコーダ。純 C、IDF 非依存。
 * レイアウトの正は docs/WEB_API.md 6 章「KVM の状態の押し出し」、位置づけは docs/INTERFACES.md 6.7 の 3。
 * 内容は GET /api/v1/kvm/status（kvm_api_format_status）と矛盾してはならない（同じ kvm_ctrl_status_t から作る）。
 */
#include "kvm_api.h"
#include <string.h>

#define WS_EVENT_TYPE_KVM_STATE 0x83u

#define FLAG_PWR          (1u << 0)
#define FLAG_HDD          (1u << 1)
#define FLAG_PC_LED_VALID (1u << 2)
#define FLAG_ATX_LOCKED   (1u << 3)
#define FLAG_ATX_ANOMALY  (1u << 4)
#define FLAG_FAULT        (1u << 5)
#define FLAG_READY        (1u << 6)

/* state: GET /api/v1/kvm/status の state の文字列と同じ順（unknown=0, idle=1, switching=2, tracking=3, atx=4）。範囲外は 0 */
static uint8_t map_state(kvm_ctrl_state_t s) {
    switch (s) {
        case KVM_CTRL_STATE_UNKNOWN:   return 0;
        case KVM_CTRL_STATE_IDLE:      return 1;
        case KVM_CTRL_STATE_SWITCHING: return 2;
        case KVM_CTRL_STATE_TRACKING:  return 3;
        case KVM_CTRL_STATE_ATX:       return 4;
        default:                       return 0;
    }
}

/* last_op_kind: 0 = なし、select=1、power_press=2、power_reset=3、power_force=4。範囲外は 0 */
static uint8_t map_op_kind(kvm_ctrl_op_kind_t k) {
    switch (k) {
        case KVM_CTRL_OP_SELECT:      return 1;
        case KVM_CTRL_OP_POWER_PRESS: return 2;
        case KVM_CTRL_OP_POWER_RESET: return 3;
        case KVM_CTRL_OP_POWER_FORCE: return 4;
        default:                      return 0;
    }
}

/* last_op_result: 0 = なし、pending=1、completed=2、aborted=3。範囲外は 0 */
static uint8_t map_op_result(kvm_ctrl_op_result_t r) {
    switch (r) {
        case KVM_CTRL_OP_PENDING:   return 1;
        case KVM_CTRL_OP_COMPLETED: return 2;
        case KVM_CTRL_OP_ABORTED:   return 3;
        default:                    return 0;
    }
}

size_t kvm_api_encode_ws_event(const kvm_ctrl_status_t *st, bool ready, uint8_t out[KVM_API_WS_EVENT_LEN]) {
    if (!out) return 0;
    memset(out, 0, KVM_API_WS_EVENT_LEN);
    out[0] = WS_EVENT_TYPE_KVM_STATE;
    /* ready が false のときは st を信用しない（NULL でもよい）。st が NULL なら ready = 0 と同じ出力 */
    if (!ready || !st) return KVM_API_WS_EVENT_LEN;

    /* active_channel: 1..4 以外は 0。state が unknown のときも 0（WEB_API.md 6 章。状態 JSON の null と同じ） */
    uint8_t ch = 0;
    if (st->state != KVM_CTRL_STATE_UNKNOWN && st->active_channel >= 1 && st->active_channel <= 4) {
        ch = st->active_channel;
    }

    uint8_t flags = FLAG_READY;
    /* pc_led_valid: 表示中のチャンネルの LED が、直近 KVM_API_WS_EVENT_STALE_MS 以内に読めた。
     * そうでないときは pwr / hdd も 0 */
    if (st->pc_led_enabled && ch != 0) {
        const kvm_ctrl_pc_led_t *l = &st->pc_led[ch - 1u];
        if (l->valid && l->age_ms <= KVM_API_WS_EVENT_STALE_MS) {
            flags |= FLAG_PC_LED_VALID;
            if (l->pwr) flags |= FLAG_PWR;
            if (l->hdd) flags |= FLAG_HDD;
        }
    }
    if (st->atx_locked)  flags |= FLAG_ATX_LOCKED;
    if (st->atx_anomaly) flags |= FLAG_ATX_ANOMALY;
    if (st->fault)       flags |= FLAG_FAULT;

    out[1] = map_state(st->state);
    out[2] = ch;
    out[3] = flags;

    uint32_t cd = st->cooldown_ms > 0xFFFFu ? 0xFFFFu : st->cooldown_ms;
    out[4] = (uint8_t)(cd & 0xFFu);
    out[5] = (uint8_t)((cd >> 8) & 0xFFu);

    if (st->has_last_op) {
        uint32_t id = st->last_op.op_id;
        out[6]  = (uint8_t)(id & 0xFFu);
        out[7]  = (uint8_t)((id >> 8) & 0xFFu);
        out[8]  = (uint8_t)((id >> 16) & 0xFFu);
        out[9]  = (uint8_t)((id >> 24) & 0xFFu);
        out[10] = map_op_kind(st->last_op.kind);
        out[11] = map_op_result(st->last_op.result);
    }
    return KVM_API_WS_EVENT_LEN;
}
