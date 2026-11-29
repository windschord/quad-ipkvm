#ifndef KVM_BOARD_H
#define KVM_BOARD_H

/*
 * kvm_board: KVM 切替・ATX のボード HAL（ハードウェア抽象）。docs/INTERFACES.md 6.2 が契約。
 *
 * このヘッダーは「型」だけを定義する。GPIO の実装（極性、番号、ハードウェアタイマーによる自動解除）は、
 * 実機の配線が決まってから A-9（Antigravity）が書く。ホストでは test/host/kvm_board/ のモック HAL で検証する。
 *
 * HAL は論理値だけを話す。GPIO の極性・番号・LED の極性は、ボード実装の中に閉じる
 * （TODO(hw-verify): 値・極性・GPIO 番号は docs/HW_VERIFY.md。推測で確定しない）。
 */

#include <stdint.h>
#include <stdbool.h>
#include "kvm_logic.h" /* kvm_video_sync_state_t */

#ifdef __cplusplus
extern "C" {
#endif

/* ATX（POWER / POWER_FORCE）は 74HC139 の同じ Ē を共有するが、上限が違う（短押し / 長押し）。
 * ボードは種別ごとに別の上限を強制する。 */
typedef enum {
    KVM_BOARD_LINE_POWER = 0,
    KVM_BOARD_LINE_POWER_FORCE,
    KVM_BOARD_LINE_RESET,
    /* KVM の切替ボタン（4 本の GPIO、オープンドレイン。docs/INTERFACES.md 6.6）。**連続した値**で、
     * チャンネル = line - KVM_BOARD_LINE_KVM_1 + 1。同時に有効にできる線は、ATX と合わせて 1 本まで。 */
    KVM_BOARD_LINE_KVM_1,
    KVM_BOARD_LINE_KVM_2,
    KVM_BOARD_LINE_KVM_3,
    KVM_BOARD_LINE_KVM_4,
    KVM_BOARD_LINE_COUNT
} kvm_board_line_t;

/* read_pc_led の特別な戻り値（docs/INTERFACES.md 6.6）。-1 は「読めない」（A0/A1 は元に戻っている）。 */
#define KVM_BOARD_ERR_BUSY (-2) /* 線が有効（または読み出せない状態）。A0/A1 には触れていない。今回の更新を飛ばす */
#define KVM_BOARD_ERR_ADDR (-3) /* A0/A1 を元のアドレスに戻せなかった。呼び出し側は、フォールトとして扱う */

typedef struct {
    void *ctx;

    /* A0/A1 を設定する（channel 1..4）。全 ATX Ē・全 KVM ボタンが無効（High / High-Z）のときだけ呼ばれる。
     * ボードは、どれかの線が有効なら失敗(< 0)にする（不変条件 4 の最後の砦）。戻り値 < 0 は失敗。 */
    int (*set_addr)(void *ctx, uint8_t channel);

    /* 線を有効（ATX Ē は Low、KVM_1..4 はオープンドレイン Low）にする。max_ms 後に、ボードのハードウェアタイマーが
     * 自動で解除する（ソフトのハングへの防御）。max_ms は、種別ごとのボード側のハード上限
     * （KVM_BOARD_HARD_MAX_POWER_MS / _RESET_MS / _FORCE_MS / _KVM_MS。TODO(hw-verify)、A-9）でクランプされる。
     * 0 や上限超えは、その種別の上限に丸める。物理線が同じ POWER と POWER_FORCE も、別々の上限を強制する。
     * 同時に有効にできる線は 1 本まで（2 本目は失敗）。失敗は < 0。 */
    int (*assert_line)(void *ctx, kvm_board_line_t line, uint32_t max_ms);

    /* 線を無効（ATX Ē は High、KVM_1..4 はオープンドレイン High-Z）にする。冪等。呼び出しは常に成功しなければならない
     * （失敗するなら、ボードのフォールトとして上げる。呼び出し側は < 0 をフォールトとして扱う）。 */
    int (*release_line)(void *ctx, kvm_board_line_t line);

    /* 全線（ATX Ē + KVM_1..4）を無効（High / High-Z）にする（緊急。フォールト時、起動時、終了時）。 */
    int (*release_all)(void *ctx);

    /* KVM の LED の論理値（ビット 0..3 = ch1..4 が点灯）。LED の極性はボード側で吸収。失敗は < 0。 */
    int (*read_led_mask)(void *ctx, uint8_t *mask);

    /* 映像の同期状態。kvm_ctrl_init は、関数ポインタが NULL だと拒否する（ホストのテストとモックは、ここに値を持つ）。
     * 実機では **kvm_service が、この関数を video_status（INTERFACES.md 1.3 の提供元）を読む関数に置き換える**ので、
     * ボード側（A-9）は実装しなくてよい（NULL でも、KVM_VIDEO_SYNC_UNKNOWN を返す関数でもよい）。 */
    kvm_video_sync_state_t (*video_sync)(void *ctx);

    /* チャンネル（1..4）の PC の PWR LED / HDD LED の点灯を読む（74HC4052 経由。省略可。NULL なら未配線で、
     * kvm_ctrl は「未対応」を返す。HAL 構造体の初期化は、新しいフィールドが NULL になるようにゼロ埋めすること）。
     * A0/A1 は ATX の 74HC139 とこの 74HC4052 で共通。契約（docs/INTERFACES.md 6.6）:
     *   - どれかの線が有効なら、A0/A1 に触れず KVM_BOARD_ERR_BUSY を返す（今回の更新を飛ばすだけ。フォールトではない）。
     *   - どの線も有効でないときだけ、A0/A1 を channel に変え、74HC4052 の整定を待って読み、
     *     **読み終わったら（成功でも失敗でも）A0/A1 を、直前に set_addr で設定したアドレスに戻す**。
     *     戻せなければ KVM_BOARD_ERR_ADDR（呼び出し側は、フォールトとして扱う）。
     *   - その間、全 ATX Ē は High・全 KVM ボタンは High-Z のまま（不変条件 4）。
     *   - 失敗は < 0。-1 = 読めない（A0/A1 は元に戻っている。フォールトではない）。成功は 0 で、*pwr / *hdd に点灯を書く。
     * kvm_ctrl は、kvm_logic が IDLE でない間、線が有効な間、操作が pending の間は、この関数を呼ばない。 */
    int (*read_pc_led)(void *ctx, uint8_t channel, bool *pwr, bool *hdd);
} kvm_board_hal_t;

#ifdef __cplusplus
}
#endif

#endif /* KVM_BOARD_H */
