#!/usr/bin/env node
'use strict';

// 「PC 操作」バー（KvmPanel。docs/WEB_API.md 6 の 0x83 KVM_STATE、7 の /api/v1/kvm/*、/api/v1/power/*）のホストテスト。
// 依存なしの node だけで動く。検査:
//   (A) 純粋な関数: 0x83 のデコード、状態 API の JSON の変換、HDD の保持、データの取り方の切り替え、
//       無効の条件と理由、エラーの文言、操作の状態機械（確認・長押し・送信中）、結果の追跡、時計
//   (B) create() を、偽の DOM / fetch / タイマーの中で動かす（確認、長押し、二重送信、ポーリング、代替への切り替え）
//   (C) app.js 全体を、偽の環境で動かす（/ws の 0x83 の結線、既存の 0x80〜0x82、DENIED、401）
//   (D) index.html / app.css / app.js の静的な検査（CSP: インラインのスタイル・ハンドラ、innerHTML なし）
// `--mutations`: app.js の KVM パネルの区間に変異体を 1 か所ずつ入れ、(A)〜(D) が落ちることを確認する（全件実行）。
// 詳細は docs/KVM_PANEL_TESTS.md。

const fs = require('fs');
const path = require('path');
const vm = require('vm');

const ROOT = path.resolve(__dirname, '../..');
const WEB_DIR = path.join(ROOT, 'components/web_server/web');
const INDEX_HTML = path.join(WEB_DIR, 'index.html');
const APP_CSS = path.join(WEB_DIR, 'app.css');
const APP_JS = path.join(WEB_DIR, 'app.js');

function extractKvmPanel(source) {
    const start = source.indexOf('// ==== KVM panel (begin) ====');
    const end = source.indexOf('// ==== KVM panel (end) ====');
    if (start < 0 || end <= start) throw new Error('KVM panel block not found in app.js');
    return new Function(source.slice(start, end) + '\nreturn KvmPanel;')();
}

const flush = async () => { for (let i = 0; i < 16; i++) await Promise.resolve(); };
const clone = (v) => JSON.parse(JSON.stringify(v));

function mkEq(problems) {
    return (name, got, want) => {
        if (JSON.stringify(got) !== JSON.stringify(want)) problems.push(name + ': expected ' + JSON.stringify(want) + ', got ' + JSON.stringify(got));
    };
}

// ---------- 0x83 の組み立て（WEB_API.md 6 の表から、別に書いたもの）----------
const STATES = ['unknown', 'idle', 'switching', 'tracking', 'atx'];
const KINDS = ['none', 'select', 'power_press', 'power_reset', 'power_force'];
const RESULTS = ['none', 'pending', 'completed', 'aborted'];
function frame(o) {
    o = o || {};
    const b = new Uint8Array(12);
    b[0] = 0x83;
    b[1] = o.state === undefined ? 1 : o.state;
    b[2] = o.ch === undefined ? 2 : o.ch;
    let f = 0;
    if (o.pwr) f |= 0x01;
    if (o.hdd) f |= 0x02;
    if (o.valid === undefined || o.valid) f |= 0x04;
    if (o.locked) f |= 0x08;
    if (o.anomaly) f |= 0x10;
    if (o.fault) f |= 0x20;
    if (o.ready === undefined || o.ready) f |= 0x40;
    if (o.flags !== undefined) f = o.flags;
    b[3] = f;
    const cd = o.cooldown || 0;
    b[4] = cd & 0xFF; b[5] = (cd >>> 8) & 0xFF;
    const id = o.opId || 0;
    b[6] = id & 0xFF; b[7] = (id >>> 8) & 0xFF; b[8] = (id >>> 16) & 0xFF; b[9] = (id >>> 24) & 0xFF;
    b[10] = o.kind || 0;
    b[11] = o.result || 0;
    return b;
}

// 期待する内部の形（0x83 の表を読んで、別に書いたもの）
function expectModel(b) {
    if (b.length !== 12 || b[0] !== 0x83) return null;
    const st = b[1], ch = b[2], fl = b[3], kind = b[10], res = b[11];
    if (st > 4 || ch > 4 || kind > 4 || res > 3) return null;
    const known = st !== 0 && ch !== 0;
    const valid = (fl & 4) !== 0 && known;
    return {
        ready: (fl & 64) !== 0, state: STATES[st], activeChannel: known ? ch : null,
        pwr: valid && (fl & 1) !== 0, hdd: valid && (fl & 2) !== 0, pcLedValid: valid,
        atxLocked: (fl & 8) !== 0, atxAnomaly: (fl & 16) !== 0, fault: (fl & 32) !== 0,
        cooldownMs: b[4] + b[5] * 256, lastOpId: b[6] + b[7] * 256 + b[8] * 65536 + b[9] * 16777216,
        lastOpKind: KINDS[kind], lastOpResult: RESULTS[res]
    };
}

function baseStatus() {
    return {
        state: 'idle', active_channel: 2, video_sync: 'locked', atx_locked: false, atx_anomaly: false, fault: false, cooldown_ms: 0,
        last_op: { op_id: 7, kind: 'power_press', channel: 2, result: 'completed' },
        pc_led: [
            { channel: 1, pwr: true, hdd: false, age_ms: 120 },
            { channel: 2, pwr: false, hdd: true, age_ms: 300 },
            { channel: 3, pwr: null, hdd: null, age_ms: null },
            { channel: 4, pwr: true, hdd: true, age_ms: 820 }
        ]
    };
}

// ================= (A) 純粋な関数 =================
function checkPure(source) {
    const problems = [];
    const eq = mkEq(problems);
    let K;
    try { K = extractKvmPanel(source); } catch (e) { return [String(e.message)]; }

    // ---- 定数 ----
    eq('constants', [K.WS_KVM_STATE, K.WS_KVM_STATE_LEN, K.PUSH_STALE_MS, K.POLL_MS, K.POLL_SLOW_MS, K.LED_FRESH_MS, K.HDD_HOLD_MS, K.FORCE_HOLD_MS, K.CONFIRM_MS, K.NOTE_MS, K.OP_SEEN_MS, K.TICK_MS],
        [0x83, 12, 3000, 500, 2000, 500, 150, 1500, 8000, 8000, 3000, 50]);

    // ---- (a) 0x83 のデコード ----
    // 固定のベクトル（期待値を、手で書いた）
    eq('decode fixed vector', K.decodeKvmState(Uint8Array.from([0x83, 1, 2, 0x45, 0x0C, 0x00, 0x09, 0x00, 0x00, 0x00, 2, 2])), {
        ready: true, state: 'idle', activeChannel: 2, pwr: true, hdd: false, pcLedValid: true, atxLocked: false, atxAnomaly: false, fault: false,
        cooldownMs: 12, lastOpId: 9, lastOpKind: 'power_press', lastOpResult: 'completed'
    });
    eq('decode all flags', K.decodeKvmState(Uint8Array.from([0x83, 4, 4, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 4, 3])), {
        ready: true, state: 'atx', activeChannel: 4, pwr: true, hdd: true, pcLedValid: true, atxLocked: true, atxAnomaly: true, fault: true,
        cooldownMs: 65535, lastOpId: 4294967295, lastOpKind: 'power_force', lastOpResult: 'aborted'
    });
    eq('decode ready=0 service not started', K.decodeKvmState(Uint8Array.from([0x83, 0, 0, 0x00, 0, 0, 0, 0, 0, 0, 0, 0])), {
        ready: false, state: 'unknown', activeChannel: null, pwr: false, hdd: false, pcLedValid: false, atxLocked: false, atxAnomaly: false, fault: false,
        cooldownMs: 0, lastOpId: 0, lastOpKind: 'none', lastOpResult: 'none'
    });
    // 全バイト・全ビット: flags の 256 通り × 状態 × チャンネル、ほかのバイトの代表値
    let cases = 0;
    for (let fl = 0; fl < 256; fl++) {
        for (let st = 0; st <= 4; st++) {
            for (const ch of [0, 1, 2, 3, 4]) {
                const b = frame({ state: st, ch, flags: fl });
                eq('decode flags=' + fl + ' st=' + st + ' ch=' + ch, K.decodeKvmState(b), expectModel(b));
                cases++;
            }
        }
    }
    // 1 バイトずつ、そのバイトだけを変えて、変わる項目が 1 つだけであること
    const baseB = frame({ state: 3, ch: 3, pwr: true, valid: true, cooldown: 0x0102, opId: 0x0A0B0C0D, kind: 2, result: 1 });
    for (let pos = 4; pos <= 9; pos++) {
        for (const v of [0, 1, 0x7F, 0x80, 0xFF]) {
            const b = Uint8Array.from(baseB);
            b[pos] = v;
            eq('decode byte ' + pos + '=' + v, K.decodeKvmState(b), expectModel(b));
            cases++;
        }
    }
    for (const id of [0, 1, 255, 256, 65535, 65536, 0x01020304, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF]) {
        eq('decode opId ' + id, K.decodeKvmState(frame({ opId: id })).lastOpId, id);
        cases++;
    }
    for (const cd of [0, 1, 255, 256, 0x1234, 65535]) {
        eq('decode cooldown ' + cd, K.decodeKvmState(frame({ cooldown: cd })).cooldownMs, cd);
        cases++;
    }
    // 範囲外・長さ違い・型違いは null
    for (const [name, mut] of [
        ['state 5', (b) => { b[1] = 5; }], ['state 255', (b) => { b[1] = 255; }], ['ch 5', (b) => { b[2] = 5; }], ['ch 255', (b) => { b[2] = 255; }],
        ['kind 5', (b) => { b[10] = 5; }], ['kind 255', (b) => { b[10] = 255; }], ['result 4', (b) => { b[11] = 4; }], ['result 255', (b) => { b[11] = 255; }],
        ['type 0x82', (b) => { b[0] = 0x82; }], ['type 0x84', (b) => { b[0] = 0x84; }], ['type 0x80', (b) => { b[0] = 0x80; }], ['type 0x00', (b) => { b[0] = 0x00; }], ['type 0x03', (b) => { b[0] = 0x03; }]
    ]) {
        const b = frame({});
        mut(b);
        eq('decode rejects ' + name, K.decodeKvmState(b), null);
    }
    for (let len = 0; len <= 20; len++) {
        const b = new Uint8Array(len);
        if (len > 0) b[0] = 0x83;
        const r = K.decodeKvmState(b);
        eq('decode length ' + len, r === null, len !== 12);
    }
    eq('decode null / undefined', [K.decodeKvmState(null), K.decodeKvmState(undefined)], [null, null]);
    eq('decode plain array', K.decodeKvmState(Array.from(frame({}))), expectModel(frame({})));
    // 予約ビット（bit7）は見ない
    eq('decode reserved bit ignored', K.decodeKvmState(frame({ flags: 0xC4 })), K.decodeKvmState(frame({ flags: 0x44 })));
    // pc_led_valid = 0 のとき、pwr / hdd のビットは見ない
    const nv = K.decodeKvmState(frame({ flags: 0x43 }));
    eq('decode invalid led hides pwr/hdd', [nv.pcLedValid, nv.pwr, nv.hdd], [false, false, false]);
    // unknown のとき、チャンネルの値があっても null。unknown でなく 0 のときも null。そのとき、LED は有効にしない（チャンネルが無いので、どの PC の LED か決まらない）
    eq('decode unknown with ch', K.decodeKvmState(frame({ state: 0, ch: 3 })).activeChannel, null);
    eq('decode idle with ch 0', K.decodeKvmState(frame({ state: 1, ch: 0 })).activeChannel, null);
    for (const [st, ch] of [[0, 3], [1, 0], [0, 0], [3, 0], [4, 0]]) {
        const m = K.decodeKvmState(frame({ state: st, ch, pwr: true, hdd: true, valid: true }));
        eq('decode led invalid without a channel st=' + st + ' ch=' + ch, [m.pcLedValid, m.pwr, m.hdd], [false, false, false]);
    }

    // ---- (b) 状態 API の JSON の変換 ----
    const st0 = baseStatus();
    eq('status basic', K.modelFromStatus(st0), {
        ready: true, state: 'idle', activeChannel: 2, pwr: false, hdd: true, pcLedValid: true, atxLocked: false, atxAnomaly: false, fault: false,
        cooldownMs: 0, lastOpId: 7, lastOpKind: 'power_press', lastOpResult: 'completed'
    });
    for (let i = 0; i < 5; i++) {
        const j = baseStatus();
        j.state = STATES[i];
        j.active_channel = i === 0 ? null : 3;
        const m = K.modelFromStatus(j);
        eq('status state ' + STATES[i], [m.state, m.activeChannel], [STATES[i], i === 0 ? null : 3]);
    }
    for (const ch of [1, 2, 3, 4]) {
        const j = baseStatus();
        j.active_channel = ch;
        j.pc_led = [1, 2, 3, 4].map((c) => ({ channel: c, pwr: c % 2 === 0, hdd: c > 2, age_ms: 10 * c }));
        const m = K.modelFromStatus(j);
        eq('status uses the active channel element ' + ch, [m.pwr, m.hdd, m.pcLedValid], [ch % 2 === 0, ch > 2, true]);
    }
    {
        // 配列の順番ではなく、channel の値で選ぶ
        const j = baseStatus();
        j.active_channel = 3;
        j.pc_led = [{ channel: 3, pwr: true, hdd: false, age_ms: 5 }, { channel: 1, pwr: false, hdd: true, age_ms: 5 }];
        eq('status finds by channel field', [K.modelFromStatus(j).pwr, K.modelFromStatus(j).hdd], [true, false]);
        j.pc_led = [{ channel: 1, pwr: false, hdd: true, age_ms: 5 }];
        eq('status element missing', K.modelFromStatus(j).pcLedValid, false);
    }
    // age_ms の境界（500 までは有効、501 から無効）
    for (const [age, want] of [[0, true], [1, true], [499, true], [500, true], [501, false], [820, false], [4294967295, false], [-1, false], [null, false], [1.5, false], ['10', false]]) {
        const j = baseStatus();
        j.pc_led[1].age_ms = age;
        const m = K.modelFromStatus(j);
        eq('status age_ms ' + JSON.stringify(age), m === null ? 'null' : m.pcLedValid, want);
    }
    {
        const j = baseStatus();
        j.pc_led = null;
        let m = K.modelFromStatus(j);
        eq('status pc_led null (not wired)', [m.pcLedValid, m.pwr, m.hdd, m.state], [false, false, false, 'idle']);
        j.pc_led = undefined;
        eq('status pc_led missing', K.modelFromStatus(j).pcLedValid, false);
        j.pc_led = 'x';
        eq('status pc_led not an array', K.modelFromStatus(j).pcLedValid, false);
        const k = baseStatus();
        k.pc_led[1].pwr = null;
        eq('status pwr null', K.modelFromStatus(k).pcLedValid, false);
        k.pc_led[1].pwr = false; k.pc_led[1].hdd = null;
        eq('status hdd null', K.modelFromStatus(k).pcLedValid, false);
        const n = baseStatus();
        n.pc_led = [null, 3, { channel: 2, pwr: true, hdd: true, age_ms: 1 }];
        eq('status junk elements skipped', K.modelFromStatus(n).pcLedValid, true);
        const u = baseStatus();
        u.state = 'unknown'; u.active_channel = null;
        m = K.modelFromStatus(u);
        eq('status active_channel null', [m.activeChannel, m.pcLedValid, m.pwr, m.hdd], [null, false, false, false]);
        const u2 = baseStatus();
        u2.state = 'unknown'; u2.active_channel = 2;
        eq('status unknown state drops the channel', K.modelFromStatus(u2).activeChannel, null);
        const t = baseStatus();
        t.active_channel = null;
        eq('status idle with null channel', [K.modelFromStatus(t).activeChannel, K.modelFromStatus(t).pcLedValid], [null, false]);
        delete t.active_channel;
        eq('status active_channel missing = null', [K.modelFromStatus(t).activeChannel, K.modelFromStatus(t).pcLedValid], [null, false]);
        const w = baseStatus();
        w.state = 'unknown'; w.active_channel = null;
        w.pc_led = [{ channel: null, pwr: true, hdd: true, age_ms: 1 }];
        eq('status junk element with channel null is not the active one', K.modelFromStatus(w).pcLedValid, false);
        const o = baseStatus();
        o.pc_led = {};
        eq('status pc_led object (not an array)', K.modelFromStatus(o).pcLedValid, false);
        const d = baseStatus();
        d.pc_led = [{ channel: 2, pwr: null, hdd: null, age_ms: null }, { channel: 2, pwr: true, hdd: true, age_ms: 1 }];
        eq('status first element of the channel wins', K.modelFromStatus(d).pcLedValid, false);
    }
    for (const [name, mut] of [
        ['state unknown name', (j) => { j.state = 'ready'; }], ['state number', (j) => { j.state = 1; }], ['state missing', (j) => { delete j.state; }],
        ['channel 0', (j) => { j.active_channel = 0; }], ['channel 5', (j) => { j.active_channel = 5; }], ['channel string', (j) => { j.active_channel = '2'; }], ['channel float', (j) => { j.active_channel = 2.5; }],
        ['atx_locked string', (j) => { j.atx_locked = 'false'; }], ['atx_locked missing', (j) => { delete j.atx_locked; }],
        ['atx_anomaly missing', (j) => { delete j.atx_anomaly; }], ['fault missing', (j) => { delete j.fault; }], ['fault number', (j) => { j.fault = 0; }],
        ['cooldown negative', (j) => { j.cooldown_ms = -1; }], ['cooldown float', (j) => { j.cooldown_ms = 1.5; }], ['cooldown missing', (j) => { delete j.cooldown_ms; }], ['cooldown string', (j) => { j.cooldown_ms = '0'; }],
        ['last_op not object', (j) => { j.last_op = 5; }], ['last_op array', (j) => { j.last_op = []; }], ['last_op op_id negative', (j) => { j.last_op.op_id = -1; }],
        ['last_op op_id too big', (j) => { j.last_op.op_id = 4294967296; }], ['last_op op_id string', (j) => { j.last_op.op_id = '7'; }],
        ['last_op kind none', (j) => { j.last_op.kind = 'none'; }], ['last_op kind unknown', (j) => { j.last_op.kind = 'x'; }], ['last_op kind number', (j) => { j.last_op.kind = 2; }],
        ['last_op result none', (j) => { j.last_op.result = 'none'; }], ['last_op result unknown', (j) => { j.last_op.result = 'x'; }]
    ]) {
        const j = baseStatus();
        mut(j);
        eq('status rejects ' + name, K.modelFromStatus(j), null);
    }
    for (const bad of [null, undefined, 5, 'x', [], true]) eq('status rejects ' + JSON.stringify(bad), K.modelFromStatus(bad), null);
    eq('status auth-status shape', K.modelFromStatus({ state: 'ready', authenticated: true }), null);
    eq('status empty object', K.modelFromStatus({}), null);
    {
        const j = baseStatus();
        j.last_op = null;
        eq('status last_op null', (({ lastOpId, lastOpKind, lastOpResult }) => [lastOpId, lastOpKind, lastOpResult])(K.modelFromStatus(j)), [0, 'none', 'none']);
        delete j.last_op;
        eq('status last_op absent', K.modelFromStatus(j).lastOpId, 0);
        for (const kind of ['select', 'power_press', 'power_reset', 'power_force']) {
            for (const result of ['pending', 'completed', 'aborted']) {
                const k = baseStatus();
                k.last_op = { op_id: 4294967295, kind, channel: 1, result };
                const m = K.modelFromStatus(k);
                eq('status last_op ' + kind + '/' + result, [m.lastOpId, m.lastOpKind, m.lastOpResult], [4294967295, kind, result]);
            }
        }
        const c = baseStatus();
        c.cooldown_ms = 70000;
        eq('status cooldown clamps to u16', K.modelFromStatus(c).cooldownMs, 65535);
        c.cooldown_ms = 65535;
        eq('status cooldown 65535', K.modelFromStatus(c).cooldownMs, 65535);
        c.cooldown_ms = 12345;
        eq('status cooldown 12345', K.modelFromStatus(c).cooldownMs, 12345);
        const f = baseStatus();
        f.atx_locked = true; f.atx_anomaly = true; f.fault = true;
        const m = K.modelFromStatus(f);
        eq('status flags', [m.atxLocked, m.atxAnomaly, m.fault, m.ready], [true, true, true, true]);
    }
    // 0x83 と状態 API は、同じ内容なら同じ形になる
    {
        const j = baseStatus();
        j.pc_led[1] = { channel: 2, pwr: true, hdd: false, age_ms: 20 };
        j.cooldown_ms = 4000;
        j.atx_locked = true;
        j.last_op = { op_id: 300, kind: 'power_reset', channel: 2, result: 'pending' };
        const fromJson = K.modelFromStatus(j);
        const fromWs = K.decodeKvmState(frame({ state: 1, ch: 2, pwr: true, hdd: false, valid: true, locked: true, cooldown: 4000, opId: 300, kind: 3, result: 1 }));
        eq('status and 0x83 give the same model', fromJson, fromWs);
    }
    eq('notReadyModel', K.notReadyModel(), { ready: false, state: 'unknown', activeChannel: null, pwr: false, hdd: false, pcLedValid: false, atxLocked: false, atxAnomaly: false, fault: false, cooldownMs: 0, lastOpId: 0, lastOpKind: 'none', lastOpResult: 'none' });

    // ---- (c) HDD の 150 ms の保持（時刻を注入）----
    {
        const valid = (hdd, ch) => K.makeModel({ pcLedValid: true, hdd, activeChannel: ch === undefined ? 2 : ch });
        eq('hold: on now', K.hddHoldNext(null, 2, valid(true), 1000), 1000);
        eq('hold: on refreshes', K.hddHoldNext(1000, 2, valid(true), 1100), 1100);
        eq('hold: off keeps', K.hddHoldNext(1000, 2, valid(false), 1100), 1000);
        eq('hold: off keeps null', K.hddHoldNext(null, 2, valid(false), 1100), null);
        eq('hold: channel change drops', K.hddHoldNext(1000, 2, valid(false, 3), 1100), null);
        eq('hold: channel change with on', K.hddHoldNext(1000, 2, valid(true, 3), 1100), 1100);
        eq('hold: from no channel', K.hddHoldNext(1000, null, valid(false, 3), 1100), null);
        eq('hold: invalid drops', K.hddHoldNext(1000, 2, K.makeModel({ pcLedValid: false, hdd: false, activeChannel: 2 }), 1100), null);
        eq('hold: invalid drops even when hdd bit', K.hddHoldNext(1000, 2, K.makeModel({ pcLedValid: false, hdd: true, activeChannel: 2 }), 1100), null);
        for (const [dt, want] of [[0, true], [1, true], [100, true], [149, true], [150, false], [151, false], [1000, false], [-1, false], [-1000, false]]) {
            eq('hold shown dt=' + dt, K.hddHoldShown(5000, false, 5000 + dt), want);
        }
        eq('hold shown: on regardless', [K.hddHoldShown(null, true, 5), K.hddHoldShown(0, true, 99999)], [true, true]);
        eq('hold shown: never seen', K.hddHoldShown(null, false, 5), false);
        // 時刻 0 に点灯を見たとき（0 は「無い」ではない）
        eq('hold shown: last = 0', [K.hddHoldShown(0, false, 100), K.hddHoldShown(0, false, 150)], [true, false]);
        // 点滅の列: 10 ms 点灯、30 ms 消灯の繰り返しは、ずっと点灯に見える
        let last = null, prev = null, allOn = true;
        for (let t = 0; t < 1000; t += 10) {
            const on = (t % 40) < 10;
            const m = valid(on);
            last = K.hddHoldNext(last, prev, m, t);
            prev = 2;
            if (t >= 10 && !K.hddHoldShown(last, on, t)) allOn = false;
        }
        eq('hold: fast blink looks steady on', allOn, true);
    }

    // ---- (g) データの取り方（0x83 か、ポーリングか）----
    {
        const L = (wsOpen, pushRefAt) => ({ wsOpen, pushRefAt });
        eq('mode: ws closed', K.linkMode(L(false, 1000), 1000), 'poll');
        eq('mode: ws closed, no ref', K.linkMode(L(false, null), 1000), 'poll');
        eq('mode: open but no ref', K.linkMode(L(true, null), 1000), 'poll');
        for (const [dt, want] of [[0, 'push'], [1, 'push'], [1000, 'push'], [2999, 'push'], [3000, 'poll'], [3001, 'poll'], [60000, 'poll'], [-5, 'push']]) {
            eq('mode: dt=' + dt, K.linkMode(L(true, 10000), 10000 + dt), want);
        }
        eq('mode: ref = 0 is a time', K.linkMode(L(true, 0), 2999), 'push');
        const ready = K.makeModel({ ready: true });
        const notReady = K.makeModel({ ready: false });
        eq('interval: normal', K.pollIntervalMs(ready, false), 500);
        eq('interval: no model yet', K.pollIntervalMs(null, false), 500);
        eq('interval: not ready', K.pollIntervalMs(notReady, false), 2000);
        eq('interval: hidden tab', K.pollIntervalMs(ready, true), 2000);
        eq('interval: hidden, no model', K.pollIntervalMs(null, true), 2000);
        eq('interval: hidden and not ready', K.pollIntervalMs(notReady, true), 2000);
        eq('due: never polled', K.pollDue(null, false, 0, 500), true);
        eq('due: in flight', K.pollDue(null, true, 0, 500), false);
        eq('due: in flight and old', K.pollDue(0, true, 99999, 500), false);
        eq('due: 499', K.pollDue(1000, false, 1499, 500), false);
        eq('due: 500', K.pollDue(1000, false, 1500, 500), true);
        eq('due: 501', K.pollDue(1000, false, 1501, 500), true);
        eq('due: slow 1999', K.pollDue(1000, false, 2999, 2000), false);
        eq('due: slow 2000', K.pollDue(1000, false, 3000, 2000), true);
        eq('due: last = 0', K.pollDue(0, false, 499, 500), false);
        eq('due: clock went back', K.pollDue(5000, false, 4000, 500), true);
    }

    // ---- (d) 無効の条件と理由の優先順位（全組み合わせ）----
    {
        // 期待する理由を、独立に書いた順序表から決める（上が優先）
        const order = [
            ['no_data', (c) => c.model === null],
            ['no_link', (c) => !c.link],
            ['not_ready', (c) => !c.ready],
            ['fault', (c) => c.fault],
            ['unknown', (c) => c.state === 'unknown' || c.ch === null],
            ['switching', (c) => c.state === 'switching'],
            ['tracking', (c) => c.state === 'tracking'],
            ['atx', (c) => c.state === 'atx'],
            ['pending', (c) => c.pending],
            ['waiting', (c) => c.waiting],
            ['locked', (c) => c.kind === 'atx' && c.locked],
            ['cooldown', (c) => c.kind === 'atx' && c.cooldown > 0]
        ];
        let n = 0;
        for (const hasModel of [false, true]) {
            for (const link of [true, false]) {
                for (const ready of [true, false]) {
                    for (const fault of [false, true]) {
                        for (const state of STATES) {
                            for (const ch of [null, 3]) {
                                for (const pending of [false, true]) {
                                    for (const waiting of [false, true]) {
                                        for (const locked of [false, true]) {
                                            for (const cooldown of [0, 1, 12000]) {
                                                for (const kind of ['select', 'atx']) {
                                                    const c = { model: hasModel ? {} : null, link, ready, fault, state, ch, pending, waiting, locked, cooldown, kind };
                                                    let want = null;
                                                    for (const [code, test] of order) { if (test(c)) { want = code; break; } }
                                                    const m = hasModel ? K.makeModel({ ready, fault, state, activeChannel: ch, lastOpResult: pending ? 'pending' : 'none', atxLocked: locked, cooldownMs: cooldown }) : null;
                                                    const got = K.blockReason(m, link, kind, waiting);
                                                    if (got !== want) problems.push('blockReason ' + JSON.stringify({ hasModel, link, ready, fault, state, ch, pending, waiting, locked, cooldown, kind }) + ': expected ' + want + ', got ' + got);
                                                    n++;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        cases += n;
        // 何もなければ null（操作できる）
        eq('blockReason none', K.blockReason(K.makeModel({ state: 'idle', activeChannel: 1 }), true, 'atx', false), null);
        eq('blockReason none select', K.blockReason(K.makeModel({ state: 'idle', activeChannel: 1, atxLocked: true, cooldownMs: 9000 }), true, 'select', false), null);
        // 文言
        const texts = {
            no_data: '状態を取得しています…', no_link: '状態を取得できません', not_ready: 'KVM ボードが未接続です', fault: 'ハードウェアのフォールト',
            unknown: '表示中の PC が確定していません', switching: '切替中', tracking: '手動切替に追従中', atx: 'ATX 実行中', pending: '操作を実行中',
            waiting: '操作の反映を待っています', locked: 'ATX ロック中'
        };
        for (const code of Object.keys(texts)) eq('blockText ' + code, K.blockText(code, K.makeModel({})), texts[code]);
        for (const [ms, sec] of [[1, 1], [999, 1], [1000, 1], [1001, 2], [12000, 12], [11001, 12], [65535, 66]]) {
            eq('blockText cooldown ' + ms, K.blockText('cooldown', K.makeModel({ cooldownMs: ms })), 'クールダウン ' + sec + ' 秒');
        }
        eq('blockText null', K.blockText(null, null), '');
        eq('blockText unknown code', K.blockText('zzz', null), '');
    }

    // ---- (e) エラーの対応（WEB_API.md 7 の全エラー → 日本語）----
    {
        const E = (status, error, extra) => Object.assign({ error }, extra || {});
        const table = [
            [400, E(400, 'invalid_request'), 0, '要求が不正です。操作は実行していません'],
            [409, E(409, 'channel_mismatch', { active_channel: 3 }), 0, '表示中の PC が PC 3 に切り替わっています。操作は実行していません'],
            [409, E(409, 'channel_mismatch', { active_channel: 1 }), 0, '表示中の PC が PC 1 に切り替わっています。操作は実行していません'],
            [409, E(409, 'channel_mismatch', { active_channel: 4 }), 0, '表示中の PC が PC 4 に切り替わっています。操作は実行していません'],
            [409, E(409, 'channel_mismatch'), 0, '表示中の PC が切り替わっています。操作は実行していません'],
            [409, E(409, 'channel_mismatch', { active_channel: 9 }), 0, '表示中の PC が切り替わっています。操作は実行していません'],
            [409, E(409, 'channel_mismatch', { active_channel: null }), 0, '表示中の PC が切り替わっています。操作は実行していません'],
            [409, E(409, 'busy'), 0, '切替中または ATX 実行中のため、受け付けられません'],
            [409, E(409, 'unknown_state'), 0, '表示中の PC が確定していないため、受け付けられません'],
            [409, E(409, 'atx_locked'), 0, 'ATX がロック中のため、受け付けられません'],
            [409, E(409, 'zzz'), 0, '受け付けられませんでした（409）'],
            [429, E(429, 'cooldown'), 12, 'クールダウン中です。12 秒後にもう一度操作してください'],
            [429, E(429, 'cooldown'), 1, 'クールダウン中です。1 秒後にもう一度操作してください'],
            [429, E(429, 'cooldown'), 0.4, 'クールダウン中です。1 秒後にもう一度操作してください'],
            [429, E(429, 'cooldown'), 7.2, 'クールダウン中です。8 秒後にもう一度操作してください'],
            [429, E(429, 'cooldown'), 99999, 'クールダウン中です。3600 秒後にもう一度操作してください'],
            [429, E(429, 'cooldown'), 0, 'クールダウン中です。しばらく待ってください'],
            [429, E(429, 'cooldown'), -3, 'クールダウン中です。しばらく待ってください'],
            [429, E(429, 'cooldown'), NaN, 'クールダウン中です。しばらく待ってください'],
            [429, E(429, 'cooldown'), Infinity, 'クールダウン中です。しばらく待ってください'],
            [429, E(429, 'cooldown'), '12', 'クールダウン中です。しばらく待ってください'],
            [429, E(429, 'cooldown'), null, 'クールダウン中です。しばらく待ってください'],
            [429, E(429, 'other'), 5, '操作が多すぎます。しばらく待ってください（429）'],
            [503, E(503, 'hw_fault'), 0, 'ハードウェアのフォールトのため、操作できません'],
            [503, E(503, 'not_ready'), 0, 'KVM ボードが未接続です'],
            [503, E(503, 'zzz'), 0, '利用できません（503）'],
            [500, E(500, 'internal_error'), 0, '内部エラーが発生しました。操作は実行していません'],
            [401, E(401, 'unauthorized'), 0, 'ログインの有効期限が切れました。ログインし直してください'],
            [403, E(403, 'forbidden'), 0, 'この要求は許可されていません（403）'],
            [0, null, 0, '通信に失敗しました。操作が実行されたかは不明です。状態を確認してください'],
            [404, null, 0, '操作を受け付けられませんでした（HTTP 404）'],
            [405, null, 0, '操作を受け付けられませんでした（HTTP 405）'],
            [413, null, 0, '操作を受け付けられませんでした（HTTP 413）'],
            [415, null, 0, '操作を受け付けられませんでした（HTTP 415）'],
            [502, undefined, 0, '操作を受け付けられませんでした（HTTP 502）']
        ];
        for (const [status, body, ra, want] of table) {
            eq('apiErrorText ' + status + ' ' + JSON.stringify(body) + ' ra=' + ra, K.apiErrorText(status, body, ra), want);
        }
        // 本文がなくても、状態で決まるもの
        eq('apiErrorText 400 no body', K.apiErrorText(400, null, 0), '要求が不正です。操作は実行していません');
        eq('apiErrorText 500 no body', K.apiErrorText(500, null, 0), '内部エラーが発生しました。操作は実行していません');
        eq('apiErrorText 429 no body', K.apiErrorText(429, null, 5), '操作が多すぎます。しばらく待ってください（429）');
        eq('apiErrorText 409 no body', K.apiErrorText(409, null, 0), '受け付けられませんでした（409）');
        eq('apiErrorText 503 no body', K.apiErrorText(503, undefined, 0), '利用できません（503）');
        eq('apiErrorText error not a string', K.apiErrorText(409, { error: 5 }, 0), '受け付けられませんでした（409）');
        const seen = new Set();
        for (const [status, body, ra] of table.filter((r) => r[1] !== undefined && r[3].indexOf('PC ') < 0 && r[3].indexOf('秒') < 0)) seen.add(K.apiErrorText(status, body, ra));
        eq('apiErrorText: messages are distinct', seen.size, table.filter((r) => r[1] !== undefined && r[3].indexOf('PC ') < 0 && r[3].indexOf('秒') < 0).map((r) => r[3]).filter((v, i, a) => a.indexOf(v) === i).length);
        eq('actionLabel', [K.actionLabel('select', 3), K.actionLabel('press', 2), K.actionLabel('reset', 1), K.actionLabel('force', 4)],
            ['PC 3 への切替', 'PC 2 の電源ボタン', 'PC 1 のリセット', 'PC 4 の強制断']);
        eq('confirmText', [K.confirmText('press', 2), K.confirmText('reset', 3), K.confirmText('force', 4)],
            ['PC 2 の電源ボタンを押しますか', 'PC 3 のリセットボタンを押しますか', 'PC 4 を強制断（電源ボタンの長押し）しますか']);
        eq('cancelText', [K.cancelText('released'), K.cancelText('channel_changed'), K.cancelText('blocked'), K.cancelText('timeout'), K.cancelText('user')],
            ['強制断を取り消しました（1.5 秒押し続けてください）', '表示中の PC が変わったので取り消しました。操作は実行していません', '操作できない状態になったので取り消しました。操作は実行していません', '確認の時間が切れたので取り消しました', '取り消しました']);
    }

    // ---- (f) 操作の状態機械 ----
    {
        const F = K.flowStep;
        const idle = K.FLOW_IDLE;
        const E = (t, extra) => Object.assign({ t, now: 0, channel: 2, blocked: false }, extra || {});
        const sig = (r) => JSON.stringify([r.flow, r.send, r.cancel]);
        eq('flow: idle is frozen', Object.isFrozen(idle), true);
        // 切替
        eq('flow select: sends the target', F(idle, E('select', { target: 3 })), { flow: { phase: 'sending', kind: 'select' }, send: { kind: 'select', channel: 3 }, cancel: null });
        eq('flow select: same channel ignored', sig(F(idle, E('select', { target: 2 }))), sig({ flow: idle, send: null, cancel: null }));
        eq('flow select: blocked ignored', F(idle, E('select', { target: 3, blocked: true })).send, null);
        eq('flow select: bad target ignored', [0, 5, null, undefined, '3', 2.5].map((t) => F(idle, E('select', { target: t })).send), [null, null, null, null, null, null]);
        eq('flow select: no current channel', F(idle, E('select', { target: 3, channel: null })).send !== null, true);
        eq('flow select: during sending ignored', F({ phase: 'sending', kind: 'press' }, E('select', { target: 3 })).send, null);
        eq('flow select: during confirm ignored', F({ phase: 'confirm', kind: 'press', channel: 2, startedAt: 0 }, E('select', { target: 3 })).send, null);
        // 確認（電源・リセット）
        for (const kind of ['press', 'reset', 'force']) {
            const r = F(idle, E('request', { kind, now: 100 }));
            eq('flow request ' + kind, [r.flow, r.send], [{ phase: 'confirm', kind, channel: 2, startedAt: 100 }, null]);
        }
        eq('flow request: blocked', F(idle, E('request', { kind: 'press', blocked: true })).flow, idle);
        eq('flow request: no channel', F(idle, E('request', { kind: 'press', channel: null })).flow, idle);
        eq('flow request: bad kind', [F(idle, E('request', { kind: 'select' })).flow, F(idle, E('request', { kind: 'x' })).flow, F(idle, E('request', {})).flow], [idle, idle, idle]);
        eq('flow request: not idle', F({ phase: 'sending', kind: 'press' }, E('request', { kind: 'press' })).flow, { phase: 'sending', kind: 'press' });
        eq('flow request: during confirm', F({ phase: 'confirm', kind: 'press', channel: 2, startedAt: 0 }, E('request', { kind: 'reset' })).flow.kind, 'press');
        eq('flow request: during hold', F({ phase: 'holding', channel: 2, startedAt: 0 }, E('request', { kind: 'reset' })).flow.phase, 'holding');
        const conf = { phase: 'confirm', kind: 'press', channel: 2, startedAt: 1000 };
        eq('flow yes: sends with the current channel', F(conf, E('yes', { now: 1500 })), { flow: { phase: 'sending', kind: 'press' }, send: { kind: 'press', channel: 2 }, cancel: null });
        eq('flow yes: reset kind', F({ phase: 'confirm', kind: 'reset', channel: 2, startedAt: 0 }, E('yes', { now: 10 })).send, { kind: 'reset', channel: 2 });
        eq('flow yes: force kind (2 step)', F({ phase: 'confirm', kind: 'force', channel: 2, startedAt: 0 }, E('yes', { now: 10 })).send, { kind: 'force', channel: 2 });
        eq('flow yes: channel changed', F(conf, E('yes', { now: 1500, channel: 3 })), { flow: idle, send: null, cancel: 'channel_changed' });
        eq('flow yes: channel became unknown', F(conf, E('yes', { now: 1500, channel: null })).cancel, 'channel_changed');
        eq('flow yes: blocked', F(conf, E('yes', { now: 1500, blocked: true })), { flow: idle, send: null, cancel: 'blocked' });
        eq('flow yes: changed wins over blocked', F(conf, E('yes', { now: 1500, channel: 3, blocked: true })).cancel, 'channel_changed');
        eq('flow yes: 7999 ok', F(conf, E('yes', { now: 8999 })).send !== null, true);
        eq('flow yes: 8000 timeout', F(conf, E('yes', { now: 9000 })), { flow: idle, send: null, cancel: 'timeout' });
        eq('flow yes: blocked wins over timeout', F(conf, E('yes', { now: 99999, blocked: true })).cancel, 'blocked');
        eq('flow yes: not in confirm', [F(idle, E('yes')).send, F({ phase: 'holding', channel: 2, startedAt: 0 }, E('yes')).send, F({ phase: 'sending', kind: 'press' }, E('yes')).send], [null, null, null]);
        eq('flow yes: twice (second one is in sending)', F(F(conf, E('yes', { now: 1500 })).flow, E('yes', { now: 1501 })).send, null);
        eq('flow no', F(conf, E('no')), { flow: idle, send: null, cancel: 'user' });
        eq('flow no: not in confirm', F(idle, E('no')).cancel, null);
        eq('flow no: during hold', F({ phase: 'holding', channel: 2, startedAt: 0 }, E('no')).flow.phase, 'holding');
        eq('flow cancel: confirm', F(conf, E('cancel')).cancel, 'user');
        eq('flow cancel: hold', F({ phase: 'holding', channel: 2, startedAt: 0 }, E('cancel')).cancel, 'user');
        eq('flow cancel: idle / sending', [F(idle, E('cancel')).cancel, F({ phase: 'sending', kind: 'press' }, E('cancel')).flow.phase], [null, 'sending']);
        // 確認の tick
        eq('flow tick confirm: keeps', F(conf, E('tick', { now: 1000 + 7999 })).flow, conf);
        eq('flow tick confirm: timeout at 8000', F(conf, E('tick', { now: 9000 })), { flow: idle, send: null, cancel: 'timeout' });
        eq('flow tick confirm: channel changed', F(conf, E('tick', { now: 1100, channel: 4 })).cancel, 'channel_changed');
        eq('flow tick confirm: blocked', F(conf, E('tick', { now: 1100, blocked: true })).cancel, 'blocked');
        eq('flow tick confirm: never sends', F(conf, E('tick', { now: 1100 })).send, null);
        // 長押し
        const hold0 = F(idle, E('holdStart', { now: 5000 }));
        eq('flow holdStart', [hold0.flow, hold0.send], [{ phase: 'holding', channel: 2, startedAt: 5000 }, null]);
        eq('flow holdStart: blocked', F(idle, E('holdStart', { blocked: true })).flow, idle);
        eq('flow holdStart: no channel', F(idle, E('holdStart', { channel: null })).flow, idle);
        eq('flow holdStart: not idle', [F(conf, E('holdStart')).flow, F({ phase: 'sending', kind: 'press' }, E('holdStart')).flow.phase], [conf, 'sending']);
        const hold = hold0.flow;
        eq('flow hold: 1499 keeps', F(hold, E('tick', { now: 5000 + 1499 })), { flow: hold, send: null, cancel: null });
        eq('flow hold: 1500 sends', F(hold, E('tick', { now: 5000 + 1500 })), { flow: { phase: 'sending', kind: 'force' }, send: { kind: 'force', channel: 2 }, cancel: null });
        eq('flow hold: 3000 sends', F(hold, E('tick', { now: 8000 })).send, { kind: 'force', channel: 2 });
        eq('flow hold: 0 keeps', F(hold, E('tick', { now: 5000 })).send, null);
        eq('flow hold: release cancels', F(hold, E('holdEnd', { now: 5000 + 1000 })), { flow: idle, send: null, cancel: 'released' });
        eq('flow hold: release at 1499 cancels', F(hold, E('holdEnd', { now: 5000 + 1499 })).send, null);
        eq('flow hold: release at 1500 still cancels (tick decides)', [F(hold, E('holdEnd', { now: 5000 + 1500 })).send, F(hold, E('holdEnd', { now: 5000 + 1500 })).cancel], [null, 'released']);
        eq('flow hold: release when idle', F(idle, E('holdEnd')).cancel, null);
        eq('flow hold: release after send', F({ phase: 'sending', kind: 'force' }, E('holdEnd')).flow.phase, 'sending');
        eq('flow hold: release during confirm', F(conf, E('holdEnd')).flow, conf);
        eq('flow hold: channel changed', F(hold, E('tick', { now: 5100, channel: 3 })), { flow: idle, send: null, cancel: 'channel_changed' });
        eq('flow hold: channel changed at 1500', F(hold, E('tick', { now: 6500, channel: 3 })).send, null);
        eq('flow hold: blocked', F(hold, E('tick', { now: 5100, blocked: true })), { flow: idle, send: null, cancel: 'blocked' });
        eq('flow hold: blocked at 1500', F(hold, E('tick', { now: 6500, blocked: true })).send, null);
        eq('flow hold: sends the current channel', F({ phase: 'holding', channel: 4, startedAt: 0 }, E('tick', { now: 1500, channel: 4 })).send, { kind: 'force', channel: 4 });
        // 送信中
        const sending = { phase: 'sending', kind: 'press' };
        eq('flow done', F(sending, E('done')), { flow: idle, send: null, cancel: null });
        eq('flow done: not sending', F(conf, E('done')).flow, conf);
        eq('flow sending: ignores everything', ['select', 'request', 'holdStart', 'holdEnd', 'yes', 'no', 'cancel', 'tick'].map((t) => F(sending, E(t, { target: 3, kind: 'press', now: 99999 })).send), [null, null, null, null, null, null, null, null]);
        eq('flow unknown event', F(conf, E('zzz')).flow, conf);

        // 乱数の列で、送信の条件（不変条件）を、別の実装で確かめる
        let seed = 12345;
        const rnd = (n) => { seed = (Math.imul(seed, 1103515245) + 12345) >>> 0; return (seed >>> 8) % n; };
        let bad = null;
        for (let run = 0; run < 400 && bad === null; run++) {
            let flow = idle;
            let shadow = { phase: 'idle' };
            let t = 0;
            for (let step = 0; step < 60 && bad === null; step++) {
                t += rnd(4) === 0 ? rnd(2500) : rnd(120);
                const typ = ['select', 'request', 'holdStart', 'holdEnd', 'yes', 'no', 'cancel', 'tick', 'tick', 'done'][rnd(10)];
                const ch = [null, 1, 2, 2, 2, 3][rnd(6)];
                const ev = { t: typ, now: t, channel: ch, blocked: rnd(6) === 0, kind: ['press', 'reset', 'force'][rnd(3)], target: [1, 2, 3, 4, 0][rnd(5)] };
                const r = F(flow, ev);
                // 送るのは、次の場合だけ
                let allowed = false;
                if (r.send !== null) {
                    if (flow.phase === 'idle' && ev.t === 'select') allowed = !ev.blocked && ev.target >= 1 && ev.target <= 4 && ev.target !== ev.channel && r.send.kind === 'select' && r.send.channel === ev.target;
                    else if (flow.phase === 'confirm' && ev.t === 'yes') allowed = ev.channel === flow.channel && !ev.blocked && ev.now - flow.startedAt < 8000 && r.send.kind === flow.kind && r.send.channel === ev.channel;
                    else if (flow.phase === 'holding' && ev.t === 'tick') allowed = ev.channel === flow.channel && !ev.blocked && ev.now - flow.startedAt >= 1500 && r.send.kind === 'force' && r.send.channel === ev.channel;
                    if (!allowed) bad = 'run ' + run + ' step ' + step + ': unexpected send ' + JSON.stringify([flow, ev, r]);
                    if (r.flow.phase !== 'sending') bad = 'send without sending phase ' + JSON.stringify([flow, ev, r]);
                }
                if (flow.phase === 'sending' && r.flow.phase !== 'sending' && ev.t !== 'done') bad = 'left sending without done ' + JSON.stringify([flow, ev, r]);
                if (flow.phase === 'sending' && r.send !== null) bad = 'second send while sending ' + JSON.stringify([flow, ev, r]);
                if (r.cancel !== null && r.flow.phase !== 'idle') bad = 'cancel but not idle';
                flow = r.flow;
                shadow = flow;
            }
        }
        eq('flow fuzz invariants', bad, null);
        cases += 400 * 60;
    }

    // ---- (h) 結果の追跡 ----
    {
        const T = K.trackStep;
        const tr = (extra) => Object.assign({ opId: 9, kind: 'power_press', label: 'PC 2 の電源ボタン', acceptedAt: 1000, seen: false }, extra || {});
        const M = (id, kind, result) => K.makeModel({ lastOpId: id, lastOpKind: kind, lastOpResult: result });
        eq('track: null', T(null, M(9, 'power_press', 'completed'), 5000), { track: null, note: null });
        eq('track: completed', T(tr(), M(9, 'power_press', 'completed'), 1100), { track: null, note: { text: 'PC 2 の電源ボタン: 完了', kind: 'ok' } });
        eq('track: aborted', T(tr(), M(9, 'power_press', 'aborted'), 1100), { track: null, note: { text: 'PC 2 の電源ボタン: 中断', kind: 'error' } });
        eq('track: pending marks seen', T(tr(), M(9, 'power_press', 'pending'), 1100), { track: tr({ seen: true }), note: null });
        eq('track: pending keeps seen', T(tr({ seen: true }), M(9, 'power_press', 'pending'), 9000), { track: tr({ seen: true }), note: null });
        eq('track: result none keeps waiting', T(tr(), M(9, 'power_press', 'none'), 1100), { track: tr(), note: null });
        eq('track: other id (not seen yet) waits', T(tr(), M(8, 'power_press', 'completed'), 1100), { track: tr(), note: null });
        eq('track: other id (not seen) 2999 waits', T(tr(), M(8, 'power_press', 'completed'), 1000 + 2999).track, tr());
        eq('track: other id (not seen) 3000 gives up', T(tr(), M(8, 'power_press', 'completed'), 1000 + 3000), { track: null, note: { text: 'PC 2 の電源ボタン: 結果を確認できませんでした', kind: 'info' } });
        eq('track: other id (seen) = replaced', T(tr({ seen: true }), M(10, 'power_reset', 'completed'), 1100), { track: null, note: { text: 'PC 2 の電源ボタン: 結果は不明です（その後、別の操作がありました）', kind: 'info' } });
        eq('track: other id (seen), none', T(tr({ seen: true }), M(0, 'none', 'none'), 1100).track, null);
        eq('track: same id, other kind is not mine (not seen)', T(tr(), M(9, 'power_reset', 'completed'), 1100), { track: tr(), note: null });
        eq('track: same id, other kind (seen) = replaced', T(tr({ seen: true }), M(9, 'select', 'completed'), 1100).track, null);
        eq('track: select kind', T(tr({ kind: 'select', label: 'PC 3 への切替' }), M(9, 'select', 'completed'), 1100).note, { text: 'PC 3 への切替: 完了', kind: 'ok' });
        eq('track: u32 id', T(tr({ opId: 4294967295 }), M(4294967295, 'power_press', 'completed'), 1100).note.kind, 'ok');
        eq('track: does not mutate', (() => { const a = tr(); T(a, M(9, 'power_press', 'pending'), 1); return a.seen; })(), false);
    }

    // ---- 時計 ----
    {
        let raw = 1000;
        const c = K.makeClock(() => raw);
        eq('clock: starts at 0', c(), 0);
        raw = 1500;
        eq('clock: advances', c(), 500);
        raw = 1500;
        eq('clock: no change', c(), 500);
        raw = 1000;
        eq('clock: backwards does not move', c(), 500);
        raw = 1100;
        eq('clock: advances after going back', c(), 600);
        raw = 1100 + 3600000;
        eq('clock: a jump advances at most 1 s', c(), 1600);
        raw += 1000;
        eq('clock: exactly 1 s', c(), 2600);
        raw += 1001;
        eq('clock: 1001 is capped', c(), 3600);
        raw += 999;
        eq('clock: 999', c(), 4599);
    }

    // ---- 画面の内容（buildView）----
    {
        const flowIdle = K.FLOW_IDLE;
        const S = (extra) => Object.assign({ model: K.makeModel({ state: 'idle', activeChannel: 2, pcLedValid: true, pwr: true }), linkOk: true, link: { wsOpen: true, pushRefAt: 0 }, hddLastOnAt: null, flow: flowIdle, track: null }, extra || {});
        let v = K.buildView(S(), 100);
        eq('view: normal', [v.sourceText, v.channelText, v.pwr.text, v.hdd.text, v.reason, v.confirm, v.hold, v.anomaly], ['リアルタイム', '表示中: PC 2', '点灯', '消灯', '', null, null, false]);
        eq('view: channel buttons', v.ch.map((c) => [c.n, c.current, c.disabled]), [[1, false, false], [2, true, true], [3, false, false], [4, false, false]]);
        eq('view: actions enabled', [v.press.disabled, v.reset.disabled, v.force.disabled], [false, false, false]);
        eq('view: led labels', [v.pwr.label, v.hdd.label, v.pwr.glyph, v.hdd.glyph, v.pwr.st, v.hdd.st], ['PWR LED: 点灯', 'HDD LED: 消灯', '●', '○', 'on', 'off']);
        v = K.buildView(S({ link: { wsOpen: false, pushRefAt: null } }), 100);
        eq('view: poll source', v.sourceText, '定期取得');
        v = K.buildView(S({ model: K.makeModel({ state: 'idle', activeChannel: 2, pcLedValid: false }) }), 100);
        eq('view: led invalid', [v.pwr.st, v.pwr.glyph, v.pwr.text, v.pwr.label, v.hdd.st, v.hdd.text], ['unknown', '—', '不明', 'PWR LED: 不明', 'unknown', '不明']);
        v = K.buildView(S({ linkOk: false }), 100);
        eq('view: link lost', [v.pwr.st, v.hdd.st, v.reason, v.press.disabled, v.ch.every((c) => c.disabled)], ['unknown', 'unknown', '状態を取得できません', true, true]);
        v = K.buildView(S({ model: null }), 100);
        eq('view: no data', [v.channelText, v.pwr.st, v.reason, v.press.disabled, v.ch.every((c) => c.disabled && !c.current)], ['表示中: —', 'unknown', '状態を取得しています…', true, true]);
        v = K.buildView(S({ model: K.makeModel({ state: 'idle', activeChannel: 1, pcLedValid: true, hdd: false }), hddLastOnAt: 50 }), 100);
        eq('view: hdd held', v.hdd.st, 'on');
        v = K.buildView(S({ model: K.makeModel({ state: 'idle', activeChannel: 1, pcLedValid: true, hdd: false }), hddLastOnAt: 50 }), 200);
        eq('view: hdd hold expired (150)', v.hdd.st, 'off');
        v = K.buildView(S({ model: K.makeModel({ state: 'idle', activeChannel: 1, pcLedValid: true, hdd: true }), hddLastOnAt: null }), 200);
        eq('view: hdd on', v.hdd.st, 'on');
        v = K.buildView(S({ model: K.makeModel({ state: 'idle', activeChannel: 1, pcLedValid: false, hdd: false }), hddLastOnAt: 90 }), 100);
        eq('view: hdd hold ignored when led is invalid', v.hdd.st, 'unknown');
        v = K.buildView(S({ model: K.makeModel({ ready: false }) }), 100);
        eq('view: not ready', [v.reason, v.press.disabled, v.reset.disabled, v.force.disabled, v.ch.every((c) => c.disabled)], ['KVM ボードが未接続です', true, true, true, true]);
        v = K.buildView(S({ model: K.makeModel({ state: 'idle', activeChannel: 2, atxLocked: true }) }), 100);
        eq('view: atx locked blocks atx but not select', [v.reason, v.press.disabled, v.ch.map((c) => c.disabled)], ['ATX ロック中', true, [false, true, false, false]]);
        v = K.buildView(S({ model: K.makeModel({ state: 'idle', activeChannel: 2, cooldownMs: 12000 }) }), 100);
        eq('view: cooldown', [v.reason, v.press.disabled, v.ch[0].disabled], ['クールダウン 12 秒', true, false]);
        v = K.buildView(S({ model: K.makeModel({ state: 'idle', activeChannel: 2, atxAnomaly: true }) }), 100);
        eq('view: anomaly shows but does not block', [v.anomaly, v.press.disabled], [true, false]);
        v = K.buildView(S({ flow: { phase: 'sending', kind: 'press' } }), 100);
        eq('view: sending', [v.reason, v.press.disabled, v.reset.disabled, v.force.disabled, v.ch.every((c) => c.disabled)], ['送信中…', true, true, true, true]);
        v = K.buildView(S({ flow: { phase: 'confirm', kind: 'press', channel: 2, startedAt: 0 } }), 100);
        eq('view: confirm', [v.confirm, v.press.disabled, v.reset.disabled, v.force.disabled, v.ch.every((c) => c.disabled)], [{ text: 'PC 2 の電源ボタンを押しますか' }, true, true, true, true]);
        v = K.buildView(S({ flow: { phase: 'holding', channel: 2, startedAt: 1000 } }), 1000 + 750);
        eq('view: holding 50%', [v.hold.progress, v.force.disabled, v.press.disabled, v.reset.disabled, v.hold.text], [50, false, true, true, 'PC 2 の強制断: 押し続けてください（離すと取り消します）']);
        eq('view: holding progress points', [0, 15, 300, 1499, 1500, 2500].map((d) => K.buildView(S({ flow: { phase: 'holding', channel: 2, startedAt: 1000 } }), 1000 + d).hold.progress), [0, 1, 20, 99, 100, 100]);
        eq('view: holding progress never negative', K.buildView(S({ flow: { phase: 'holding', channel: 2, startedAt: 1000 } }), 900).hold.progress, 0);
        v = K.buildView(S({ track: { opId: 1, kind: 'power_press', label: 'x', acceptedAt: 0, seen: false } }), 100);
        eq('view: waiting for the op to show up', [v.reason, v.press.disabled, v.ch[0].disabled], ['操作の反映を待っています', true, true]);
        v = K.buildView(S({ track: { opId: 1, kind: 'power_press', label: 'x', acceptedAt: 0, seen: true } }), 100);
        eq('view: seen op does not wait', [v.reason, v.press.disabled], ['', false]);
        v = K.buildView(S({ model: K.makeModel({ state: 'unknown', activeChannel: null }) }), 100);
        eq('view: unknown state', [v.channelText, v.reason, v.ch.every((c) => c.disabled && !c.current)], ['表示中: —', '表示中の PC が確定していません', true]);
        eq('view: mode follows the link', [K.buildView(S({ link: { wsOpen: true, pushRefAt: 0 } }), 2999).mode, K.buildView(S({ link: { wsOpen: true, pushRefAt: 0 } }), 3000).mode], ['push', 'poll']);
        cases += 40;
    }

    problems.push.apply(problems, []);
    checkPure.cases = cases;
    return problems;
}

// ================= 偽の DOM・タイマー・サーバー =================
function parseIndexHtml(html) {
    const out = {};
    const re = /<(\w+)((?:\s+[\w-]+(?:="[^"]*")?)*)\s*>/g;
    let m;
    while ((m = re.exec(html)) !== null) {
        const attrs = m[2];
        const id = /\sid="([^"]*)"/.exec(attrs);
        if (!id) continue;
        const cls = /\sclass="([^"]*)"/.exec(attrs);
        out[id[1]] = { tag: m[1], attrs, classes: cls ? cls[1].split(/\s+/).filter(Boolean) : [], checked: /\schecked(\s|$)/.test(attrs) };
    }
    return out;
}

function makeDom(violations, onlyKvm) {
    const infos = parseIndexHtml(fs.readFileSync(INDEX_HTML, 'utf8'));
    const byId = {};
    const docListeners = {};
    const doc = {
        hidden: false, fullscreenEnabled: false, fullscreenElement: null, pointerLockElement: null, activeElement: null,
        addEventListener(t, fn) { docListeners[t] = fn; },
        getElementById(id) { return Object.prototype.hasOwnProperty.call(byId, id) ? byId[id] : null; },
        createElement(tag) { return mkEl('created-' + tag, { tag, classes: [], attrs: '' }); },
        exitPointerLock() {}, exitFullscreen() { return Promise.resolve(); }
    };
    function mkEl(id, info) {
        const classes = new Set(info ? info.classes : []);
        const attrs = {};
        const listeners = {};
        const el = {
            id, tag: info ? info.tag : 'div', disabled: false, checked: info ? info.checked : false, _value: '', _text: '', _classes: classes, _attrs: attrs,
            _listeners: listeners, _focused: 0, _captured: [], _writes: 0,
            width: 1280, height: 720, clientWidth: 1000, clientHeight: 400, offsetWidth: 1000, offsetHeight: 400, clientLeft: 0, clientTop: 0,
            classList: {
                add(...ns) { ns.forEach((n) => classes.add(n)); },
                remove(...ns) { ns.forEach((n) => classes.delete(n)); },
                contains(n) { return classes.has(n); }
            },
            setAttribute(k, v) { if (String(k).toLowerCase() === 'style') violations.push('setAttribute(style)'); attrs[k] = String(v); },
            getAttribute(k) { return Object.prototype.hasOwnProperty.call(attrs, k) ? attrs[k] : null; },
            removeAttribute() {},
            addEventListener(t, fn) { (listeners[t] = listeners[t] || []).push(fn); },
            getContext() { return { drawImage() {} }; },
            getBoundingClientRect() { return { left: 0, top: 0, width: 1000, height: 400 }; },
            requestPointerLock() {},
            focus() { el._focused++; doc.activeElement = el; },
            setPointerCapture(pid) { el._captured.push(pid); },
            appendChild(c) { return c; },
            get value() { return el._value; },
            set value(v) { el._value = v; },
            get textContent() { return el._text; },
            set textContent(v) { el._writes++; el._text = String(v); },
            get innerHTML() { return ''; },
            set innerHTML(_) { violations.push('innerHTML on ' + id); },
            get style() {
                if (id === 'video') return { set width(_) {}, set height(_) {} };
                violations.push('style on ' + id);
                return {};
            }
        };
        return el;
    }
    for (const id of Object.keys(infos)) {
        if (onlyKvm && !/^kvm-/.test(id)) continue;
        byId[id] = mkEl(id, infos[id]);
    }
    return { doc, byId, docListeners, infos };
}

function fire(el, type, ev) {
    const e = Object.assign({ type, defaultPrevented: false, preventDefault() { this.defaultPrevented = true; } }, ev || {});
    (el._listeners[type] || []).forEach((fn) => fn(e));
    return e;
}

function makeSched(clock) {
    const timers = [];
    let seq = 0;
    const s = {
        timers,
        setTimeout(fn, ms) { const id = ++seq; timers.push({ id, fn, at: clock.t + ms, every: 0, seq: id }); return id; },
        clearTimeout(id) { const i = timers.findIndex((t) => t.id === id); if (i >= 0) timers.splice(i, 1); },
        setInterval(fn, ms) { const id = ++seq; timers.push({ id, fn, at: clock.t + ms, every: ms, seq: id }); return id; },
        clearInterval(id) { const i = timers.findIndex((t) => t.id === id); if (i >= 0) timers.splice(i, 1); },
        async advance(ms) {
            const end = clock.t + ms;
            for (let guard = 0; guard < 1000000; guard++) {
                let k = -1;
                for (let j = 0; j < timers.length; j++) {
                    if (timers[j].at <= end && (k < 0 || timers[j].at < timers[k].at || (timers[j].at === timers[k].at && timers[j].seq < timers[k].seq))) k = j;
                }
                if (k < 0) break;
                const t = timers[k];
                if (t.at > clock.t) clock.t = t.at;
                if (t.every) { t.at += t.every; } else { timers.splice(k, 1); }
                t.fn();
                await flush();
            }
            clock.t = end;
            await flush();
        }
    };
    return s;
}

// 偽のサーバー: handler(req) が { status, body, headers } か { hold: true }（応答を保留し、req.release(resp) で返す）か { net: true }
function makeServer() {
    const srv = {
        requests: [],
        handler: () => ({ status: 200, body: {} }),
        fetch(url, init) {
            init = init || {};
            const req = { url, method: init.method || 'GET', body: init.body === undefined ? null : init.body, headers: init.headers || null, credentials: init.credentials, signal: init.signal };
            srv.requests.push(req);
            const mk = (r) => ({
                ok: r.status >= 200 && r.status < 300, status: r.status,
                json: async () => { if (r.badJson) throw new Error('bad json'); return clone(r.body === undefined ? null : r.body); },
                headers: { get: (k) => (r.headers && Object.prototype.hasOwnProperty.call(r.headers, k) ? String(r.headers[k]) : null) }
            });
            const r = srv.handler(req);
            if (r && r.net) return Promise.reject(new Error('network'));
            if (r && r.hold) {
                return new Promise((resolve, reject) => {
                    req.release = (resp) => (resp && resp.net ? reject(new Error('network')) : resolve(mk(resp)));
                    if (init.signal) init.signal.addEventListener('abort', () => reject(new Error('aborted')));
                });
            }
            return Promise.resolve(mk(r));
        },
        posts() { return srv.requests.filter((r) => r.method === 'POST'); },
        gets() { return srv.requests.filter((r) => r.url === '/api/v1/kvm/status'); }
    };
    return srv;
}

class FakeAbortController {
    constructor() {
        const listeners = [];
        this.signal = { aborted: false, addEventListener: (t, fn) => listeners.push(fn) };
        this.abort = () => { this.signal.aborted = true; listeners.forEach((fn) => fn()); };
    }
}

// ================= (B) create() を、偽の環境で動かす =================
function makePanelEnv(source, opts) {
    opts = opts || {};
    const K = extractKvmPanel(source);
    const violations = [];
    const dom = makeDom(violations, true);
    const clock = { t: 0 };
    const sched = makeSched(clock);
    const server = makeServer();
    const calls = { unauthorized: 0 };
    const input = { enabled: false };
    const deps = {
        document: dom.doc, fetch: (url, init) => server.fetch(url, init),
        setInterval: sched.setInterval, clearInterval: sched.clearInterval, setTimeout: sched.setTimeout, clearTimeout: sched.clearTimeout,
        AbortController: opts.abort ? FakeAbortController : null, now: () => clock.t, isInputEnabled: () => input.enabled,
        onUnauthorized: () => { calls.unauthorized++; if (!opts.keepOnUnauthorized) env.panel.stop(); }
    };
    const env = {
        K, dom, clock, sched, server, calls, input, violations, panel: null,
        // 本物のサーバーは、変化がなくても 1 秒ごとに 0x83 を送る（WEB_API.md 6）。advance() は、最後に押した内容を 1 秒ごとに再送する
        autoHb: true, last: null, hbAt: 0,
        el: (id) => dom.byId[id],
        text: (id) => dom.byId[id]._text,
        disabled: (id) => dom.byId[id].disabled,
        visible: (id) => !dom.byId[id]._classes.has('kvm-hidden'),
        attr: (id, k) => dom.byId[id].getAttribute(k),
        click: (id, ev) => fire(dom.byId[id], 'click', ev),
        async advance(ms) {
            const end = clock.t + ms;
            while (clock.t < end) {
                const hb = env.autoHb && env.last !== null;
                if (hb && env.hbAt <= clock.t) { env.push(env.last); continue; }
                await sched.advance((hb ? Math.min(end, env.hbAt) : end) - clock.t);
            }
        },
        push: (o) => { env.last = o; env.hbAt = clock.t + 1000; env.panel.onPush(o instanceof Uint8Array ? o : frame(o)); },
        leds: () => [env.attr('kvm-pwr', 'aria-label'), env.attr('kvm-hdd', 'aria-label')],
        chStates: () => [1, 2, 3, 4].map((n) => [env.disabled('kvm-ch-' + n), env.attr('kvm-ch-' + n, 'aria-current')]),
        acts: () => [env.disabled('kvm-btn-press'), env.disabled('kvm-btn-reset'), env.disabled('kvm-btn-force')]
    };
    env.panel = K.create(deps);
    return env;
}

// 画面を動かす（/ws が開いていて、0x83 が届く状態にする）
function startPush(source, first, opts) {
    const e = makePanelEnv(source, opts);
    e.panel.start();
    e.panel.onWsOpen();
    e.push(first === undefined ? { state: 1, ch: 2, pwr: true } : first);
    return e;
}

async function checkPanel(source) {
    const problems = [];
    const eq = mkEq(problems);
    const guard = async (name, fn) => {
        try { await fn(); } catch (e) { problems.push(name + ': threw ' + (e && e.stack ? e.stack.split('\n').slice(0, 3).join(' | ') : e)); }
    };
    const okPower = (opId) => ({ status: 202, body: { result: 'accepted', channel: 2, action: 'press', op_id: opId } });

    // 1. 0x83 で表示が変わる（LED、チャンネル、無効の理由）
    await guard('panel/push display', async () => {
        const e = startPush(source, { state: 1, ch: 2, pwr: true, hdd: false });
        eq('1 leds', e.leds(), ['PWR LED: 点灯', 'HDD LED: 消灯']);
        eq('1 led glyphs and words', [e.text('kvm-pwr'), e.text('kvm-pwr-text'), e.text('kvm-hdd'), e.text('kvm-hdd-text')], ['●', '点灯', '○', '消灯']);
        eq('1 led classes', [e.el('kvm-pwr')._classes.has('kvm-led-on'), e.el('kvm-pwr')._classes.has('kvm-led-unknown'), e.el('kvm-hdd')._classes.has('kvm-led-off'), e.el('kvm-hdd')._classes.has('kvm-led-on')], [true, false, true, false]);
        eq('1 target and source', [e.text('kvm-target'), e.text('kvm-source')], ['表示中: PC 2', 'リアルタイム']);
        eq('1 channel buttons', e.chStates(), [[false, 'false'], [true, 'true'], [false, 'false'], [false, 'false']]);
        eq('1 current channel class', [1, 2, 3, 4].map((n) => e.el('kvm-ch-' + n)._classes.has('kvm-ch-current')), [false, true, false, false]);
        eq('1 actions enabled, no reason', [e.acts(), e.text('kvm-reason')], [[false, false, false], '']);
        eq('1 anomaly hidden, message/error hidden', [e.visible('kvm-anomaly'), e.visible('kvm-message'), e.visible('kvm-error'), e.visible('kvm-confirm'), e.visible('kvm-force-progress')], [false, false, false, false, false]);
        // 無効の LED は「—」
        e.push({ state: 1, ch: 2, valid: false });
        eq('1 invalid led', [e.leds(), e.text('kvm-pwr'), e.text('kvm-pwr-text'), e.el('kvm-pwr')._classes.has('kvm-led-unknown'), e.el('kvm-pwr')._classes.has('kvm-led-on')], [['PWR LED: 不明', 'HDD LED: 不明'], '—', '不明', true, false]);
        // チャンネルの切り替え
        e.push({ state: 1, ch: 4, pwr: false, hdd: true });
        eq('1 channel 4', [e.text('kvm-target'), e.chStates(), e.leds()], ['表示中: PC 4', [[false, 'false'], [false, 'false'], [false, 'false'], [true, 'true']], ['PWR LED: 消灯', 'HDD LED: 点灯']]);
        // 無効の条件と理由
        for (const [o, reason, atxOff, chOff] of [
            [{ state: 2, ch: 4 }, '切替中', true, true],
            [{ state: 3, ch: 4 }, '手動切替に追従中', true, true],
            [{ state: 4, ch: 4 }, 'ATX 実行中', true, true],
            [{ state: 0, ch: 0 }, '表示中の PC が確定していません', true, true],
            [{ state: 1, ch: 4, locked: true }, 'ATX ロック中', true, false],
            [{ state: 1, ch: 4, cooldown: 12000 }, 'クールダウン 12 秒', true, false],
            [{ state: 1, ch: 4, fault: true }, 'ハードウェアのフォールト', true, true],
            [{ state: 0, ch: 0, ready: false }, 'KVM ボードが未接続です', true, true],
            [{ state: 1, ch: 4, kind: 2, result: 1, opId: 3 }, '操作を実行中', true, true],
            [{ state: 1, ch: 4 }, '', false, false]
        ]) {
            e.push(o);
            const ch = e.chStates().map((c) => c[0]);
            eq('1 reason ' + JSON.stringify(o), [e.text('kvm-reason'), e.acts().every((d) => d === atxOff), ch.filter((d, i) => i + 1 !== (o.ch || 0)).every((d) => d === chOff)], [reason, true, true]);
        }
        e.push({ state: 1, ch: 4, anomaly: true });
        eq('1 anomaly shown', [e.visible('kvm-anomaly'), e.acts()], [true, [false, false, false]]);
        eq('1 no violations, no requests', [e.violations, e.server.posts().length], [[], 0]);
        // 長さが違う 0x83、型の違うフレームは無視（表示は変わらない）
        e.push({ state: 1, ch: 3, pwr: true });
        const before = [e.text('kvm-target'), e.leds()];
        e.panel.onPush(new Uint8Array(11));
        e.panel.onPush(new Uint8Array(13));
        e.panel.onPush(Uint8Array.from([0x83]));
        e.panel.onPush(frame({ state: 9 }));
        eq('1 malformed frames ignored', [e.text('kvm-target'), e.leds()], before);
    });

    // 2. HDD の 150 ms の保持
    await guard('panel/hdd hold', async () => {
        const e = startPush(source, { state: 1, ch: 2, hdd: false });
        await e.advance(100);
        e.push({ state: 1, ch: 2, hdd: true });
        eq('2 on', e.attr('kvm-hdd', 'aria-label'), 'HDD LED: 点灯');
        await e.advance(20);
        e.push({ state: 1, ch: 2, hdd: false });
        eq('2 held after off', e.attr('kvm-hdd', 'aria-label'), 'HDD LED: 点灯');
        await e.advance(129); // 249: 点灯を見てから 149 ms
        eq('2 149 ms', e.attr('kvm-hdd', 'aria-label'), 'HDD LED: 点灯');
        await e.advance(1); // 250 ms
        eq('2 150 ms: off', e.attr('kvm-hdd', 'aria-label'), 'HDD LED: 消灯');
        // 速い点滅（10 ms 点灯、30 ms 消灯）は、点灯のまま
        let allOn = true;
        for (let i = 0; i < 15; i++) {
            e.push({ state: 1, ch: 2, hdd: true });
            await e.advance(10);
            e.push({ state: 1, ch: 2, hdd: false });
            await e.advance(30);
            if (e.attr('kvm-hdd', 'aria-label') !== 'HDD LED: 点灯') allOn = false;
        }
        eq('2 fast blink steady', allOn, true);
        // PC が変わったら、前の PC の保持は引き継がない
        e.push({ state: 1, ch: 2, hdd: true });
        e.push({ state: 1, ch: 3, hdd: false });
        eq('2 channel change drops the hold', e.attr('kvm-hdd', 'aria-label'), 'HDD LED: 消灯');
        // LED が不明になれば「不明」
        e.push({ state: 1, ch: 3, hdd: true });
        e.push({ state: 1, ch: 3, valid: false });
        eq('2 invalid', e.attr('kvm-hdd', 'aria-label'), 'HDD LED: 不明');
        e.push({ state: 1, ch: 3, hdd: false });
        eq('2 after invalid, no stale hold', e.attr('kvm-hdd', 'aria-label'), 'HDD LED: 消灯');
    });

    // 3. 代替: ポーリング
    await guard('panel/polling', async () => {
        const e = makePanelEnv(source);
        e.server.handler = () => ({ status: 200, body: baseStatus() });
        e.panel.start();
        eq('3 start: no request yet', e.server.posts().length, 0);
        await e.advance(49);
        eq('3 49 ms', e.server.gets().length, 0);
        await e.advance(1);
        eq('3 50 ms: first poll', e.server.gets().length, 1);
        const g = e.server.gets()[0];
        eq('3 poll request', [g.method, g.credentials], ['GET', 'same-origin']);
        eq('3 poll display', [e.text('kvm-target'), e.text('kvm-source'), e.leds()], ['表示中: PC 2', '定期取得', ['PWR LED: 消灯', 'HDD LED: 点灯']]);
        await e.advance(499); // 549
        eq('3 549 ms', e.server.gets().length, 1);
        await e.advance(1); // 550
        eq('3 550 ms: second poll', e.server.gets().length, 2);
        await e.advance(5000);
        eq('3 steady 500 ms', e.server.gets().length, 12);
        // タブが隠れたら 2 秒
        e.dom.doc.hidden = true;
        const n0 = e.server.gets().length;
        await e.advance(1999);
        eq('3 hidden: 1999 ms later still (almost) nothing', e.server.gets().length - n0 <= 1, true);
        await e.advance(5000);
        const dn = e.server.gets().length - n0;
        eq('3 hidden: about every 2 s', dn >= 3 && dn <= 4, true);
        e.dom.doc.hidden = false;
        await e.advance(1000);
        // 0x83 が届けば、ポーリングは止まる
        e.panel.onWsOpen();
        e.push({ state: 1, ch: 3, pwr: true });
        const n1 = e.server.gets().length;
        eq('3 push switches the source', e.text('kvm-source'), 'リアルタイム');
        await e.advance(20000); // 1 秒ごとの 0x83（変化なし）
        eq('3 no polling while pushes arrive', e.server.gets().length, n1);
        // 0x83 が途切れて 3 秒: ちょうど 3 秒でポーリング
        e.autoHb = false;
        await e.advance(50 - (e.clock.t % 50));
        e.push({ state: 1, ch: 3, pwr: true });
        eq('3 aligned', e.clock.t % 50, 0);
        const n1b = e.server.gets().length;
        await e.advance(2950);
        eq('3 2950 ms after the last push: none', e.server.gets().length, n1b);
        await e.advance(50);
        eq('3 3000 ms after the last push: poll', e.server.gets().length, n1b + 1);
        eq('3 source falls back', e.text('kvm-source'), '定期取得');
        // また 0x83 が来たら止まる
        e.autoHb = true;
        e.push({ state: 1, ch: 3 });
        const n2 = e.server.gets().length;
        await e.advance(2900);
        eq('3 stopped again', e.server.gets().length, n2);
        // /ws が切れたら、すぐポーリング
        e.autoHb = false;
        e.panel.onWsClosed();
        await e.advance(50);
        eq('3 ws closed: polls at once', e.server.gets().length, n2 + 1);
        // 再接続（open）で、また push
        e.autoHb = true;
        e.panel.onWsOpen();
        e.push({ state: 1, ch: 3 });
        const n3 = e.server.gets().length;
        await e.advance(2900);
        eq('3 reopened: no polls', e.server.gets().length, n3);
        // DENIED（操作者でない）: 0x83 が来ていても、すぐポーリング
        e.autoHb = false;
        e.push({ state: 1, ch: 3 });
        e.panel.onWsDenied();
        await e.advance(50);
        eq('3 denied: polls at once', e.server.gets().length, n3 + 1);
        await e.advance(2000);
        eq('3 denied: keeps polling', e.server.gets().length, n3 + 5);
        // DENIED の後に 0x83 が来ても（来ないはずだが）、ws が開いたことになる
        eq('3 no violations', e.violations, []);
    });

    // 3b. 開いた直後は、最初の 0x83 を 3 秒まで待つ（古いファームウェアでも、3 秒後にポーリング）
    await guard('panel/open without push', async () => {
        const e = makePanelEnv(source);
        e.server.handler = () => ({ status: 200, body: baseStatus() });
        e.panel.start();
        await e.advance(100);
        const n = e.server.gets().length; // ws が開く前に、先に 1 回取れる
        e.panel.onWsOpen();
        const t0 = e.clock.t;
        await e.advance(2950 - (t0 % 50));
        eq('3b before 3 s: no new poll', e.server.gets().length, n);
        await e.advance(3050 - (e.clock.t - t0));
        eq('3b after 3 s: polling', e.server.gets().length > n, true);
    });

    // 4. ポーリングの応答: 503 not_ready、失敗、形の違い、401、飛んでいる応答の破棄
    await guard('panel/poll responses', async () => {
        const e = makePanelEnv(source);
        let reply = { status: 503, body: { error: 'not_ready' } };
        e.server.handler = () => reply;
        e.panel.start();
        await e.advance(50);
        eq('4 not_ready display', [e.text('kvm-reason'), e.acts(), e.chStates().every((c) => c[0]), e.leds()], ['KVM ボードが未接続です', [true, true, true], true, ['PWR LED: 不明', 'HDD LED: 不明']]);
        const n = e.server.gets().length;
        await e.advance(1900);
        eq('4 not_ready: slow polling (2 s)', e.server.gets().length, n);
        await e.advance(100);
        eq('4 not_ready: next at 2 s', e.server.gets().length, n + 1);
        reply = { status: 200, body: baseStatus() };
        await e.advance(2000);
        eq('4 recovered', [e.text('kvm-reason'), e.text('kvm-target')], ['', '表示中: PC 2']);
        const m = e.server.gets().length;
        await e.advance(500);
        eq('4 recovered: back to 500 ms', e.server.gets().length, m + 1);
        // 失敗: ネットワーク、500、JSON でない、形の違い
        for (const [name, r] of [['network', { net: true }], ['500', { status: 500, body: { error: 'internal_error' } }], ['bad json', { status: 200, badJson: true }], ['shape', { status: 200, body: { state: 'ready', authenticated: true } }], ['503 other', { status: 503, body: { error: 'hw_fault' } }], ['503 no body', { status: 503, badJson: true }], ['403', { status: 403, body: {} }]]) {
            reply = r;
            await e.advance(500);
            eq('4 failure ' + name, [e.text('kvm-reason'), e.acts(), e.leds()], ['状態を取得できません', [true, true, true], ['PWR LED: 不明', 'HDD LED: 不明']]);
            reply = { status: 200, body: baseStatus() };
            await e.advance(500);
            eq('4 recovers after ' + name, e.text('kvm-reason'), '');
        }
        // 401: 画面を止めて、通知する（1 回だけ）
        reply = { status: 401, body: { error: 'unauthorized' } };
        await e.advance(500);
        eq('4 401 notifies once and stops', [e.calls.unauthorized, e.sched.timers.length], [1, 0]);
        const k = e.server.gets().length;
        await e.advance(5000);
        eq('4 stopped: no more polls', e.server.gets().length, k);
        // 飛んでいる応答は、0x83 が来たら捨てる
        const e2 = makePanelEnv(source);
        e2.server.handler = () => ({ hold: true });
        e2.panel.start();
        await e2.advance(50);
        eq('4 in flight', e2.server.gets().length, 1);
        e2.panel.onWsOpen();
        e2.push({ state: 1, ch: 3, pwr: true });
        e2.server.gets()[0].release({ status: 200, body: baseStatus() }); // active_channel 2 の古い応答
        await flush();
        eq('4 late poll response dropped after a push', e2.text('kvm-target'), '表示中: PC 3');
        // 応答が戻るまでは、次のポーリングを出さない
        const e3 = makePanelEnv(source);
        e3.server.handler = () => ({ hold: true });
        e3.panel.start();
        await e3.advance(3000);
        eq('4 one request in flight at a time', e3.server.gets().length, 1);
        e3.server.gets()[0].release({ status: 200, body: baseStatus() });
        await flush();
        eq('4 response applied', e3.text('kvm-target'), '表示中: PC 2');
        await e3.advance(500);
        eq('4 next poll after the response', e3.server.gets().length, 2);
        // stop() の後の応答は使わない
        const e4 = makePanelEnv(source);
        e4.server.handler = () => ({ hold: true });
        e4.panel.start();
        await e4.advance(50);
        e4.panel.stop();
        e4.server.gets()[0].release({ status: 200, body: baseStatus() });
        await flush();
        eq('4 stop: late response ignored', [e4.text('kvm-target'), e4.sched.timers.length], ['表示中: —', 0]);
        await e4.advance(5000);
        eq('4 stop: no polls', e4.server.gets().length, 1);
        // 再び start() すると、動き出す
        e4.server.handler = () => ({ status: 200, body: baseStatus() });
        e4.panel.start();
        await e4.advance(50);
        eq('4 restart', [e4.server.gets().length, e4.text('kvm-target')], [2, '表示中: PC 2']);
        e4.panel.start();
        eq('4 start twice makes one timer', e4.sched.timers.length, 1);
    });

    // 4b. 要求の時間切れ（AbortController があるとき）: 飛んだままのポーリングと操作を、決まった時間で打ち切る
    await guard('panel/request timeouts', async () => {
        const e = makePanelEnv(source, { abort: true });
        e.server.handler = (req) => (e.server.gets().length === 1 ? { status: 200, body: baseStatus() } : { hold: true });
        e.panel.start();
        await e.advance(50);
        eq('4b first poll answered', [e.server.gets().length, e.text('kvm-reason')], [1, '']);
        await e.advance(500); // 550: 2 回目（応答が来ない）
        const g = e.server.gets();
        eq('4b hung poll issued', [g.length, g[1].signal !== undefined], [2, true]);
        await e.advance(1999);
        eq('4b 1999 ms: not aborted', [g[1].signal.aborted, e.server.gets().length], [false, 2]);
        await e.advance(1);
        eq('4b 2000 ms: aborted', g[1].signal.aborted, true);
        await e.advance(50);
        eq('4b link lost, and polling goes on', [e.text('kvm-reason'), e.server.gets().length], ['状態を取得できません', 3]);
        // 応答が戻ったら、タイマーは片づける
        e.server.handler = () => ({ status: 200, body: baseStatus() });
        await e.advance(2700);
        eq('4b recovered', e.text('kvm-reason'), '');
        eq('4b timers: only the tick (and at most one request timer)', e.sched.timers.filter((t) => !t.every).length <= 1, true);
        // 操作: 10 秒で打ち切り、結果は不明と表示して、操作できる状態に戻る
        const f = startPush(source, { state: 1, ch: 2 }, { abort: true });
        f.server.handler = () => ({ hold: true });
        f.click('kvm-btn-press'); f.click('kvm-confirm-yes');
        const pp = f.server.posts();
        eq('4b post issued', pp.length, 1);
        await f.advance(9999);
        eq('4b 9999 ms: pending', [pp[0].signal.aborted, f.text('kvm-reason'), f.acts()], [false, '送信中…', [true, true, true]]);
        await f.advance(1);
        await flush();
        eq('4b 10 s: aborted, shown as unknown', [pp[0].signal.aborted, f.text('kvm-error'), f.acts(), f.text('kvm-reason')], [true, '通信に失敗しました。操作が実行されたかは不明です。状態を確認してください', [false, false, false], '']);
        eq('4b no retry', f.server.posts().length, 1);
        // 応答が戻った操作は、タイマーを片づける（打ち切りが、後から効かない）
        const h = startPush(source, { state: 1, ch: 2 }, { abort: true });
        h.server.handler = () => okPower(3);
        h.click('kvm-btn-press'); h.click('kvm-confirm-yes');
        await flush();
        eq('4b reply clears the timer', h.sched.timers.filter((t) => !t.every).length, 0);
        // stop(): 状態を捨てる（画面は「取得中」に戻り、確認は消える）
        const s = startPush(source, { state: 1, ch: 2, pwr: true });
        s.server.handler = () => okPower(4);
        s.click('kvm-btn-press');
        s.panel.stop();
        eq('4b stop clears the screen', [s.visible('kvm-confirm'), s.text('kvm-reason'), s.leds(), s.text('kvm-target'), s.acts()], [false, '状態を取得しています…', ['PWR LED: 不明', 'HDD LED: 不明'], '表示中: —', [true, true, true]]);
        s.panel.start();
        s.panel.onWsOpen();
        s.push({ state: 1, ch: 2 });
        eq('4b restart: clean, usable', [s.visible('kvm-confirm'), s.text('kvm-message'), s.acts()], [false, '', [false, false, false]]);
        // 操作の追跡も、止めるときに捨てる
        const t = startPush(source, { state: 1, ch: 2 });
        t.server.handler = () => okPower(6);
        t.click('kvm-btn-press'); t.click('kvm-confirm-yes');
        await flush();
        eq('4b waiting for the op', t.acts(), [true, true, true]);
        t.panel.stop();
        t.panel.start();
        t.panel.onWsOpen();
        t.push({ state: 1, ch: 2 });
        eq('4b stop drops the tracking', [t.text('kvm-reason'), t.acts(), t.text('kvm-message')], ['', [false, false, false], '']);
        // 飛んでいる操作の返事は、止めた後は使わない
        const u = startPush(source, { state: 1, ch: 2 });
        u.server.handler = () => ({ hold: true });
        u.click('kvm-btn-press'); u.click('kvm-confirm-yes');
        u.panel.stop();
        u.panel.start();
        u.panel.onWsOpen();
        u.push({ state: 1, ch: 2 });
        u.server.posts()[0].release(okPower(7));
        await flush();
        eq('4b late reply after stop ignored', [u.text('kvm-message'), u.acts(), u.text('kvm-reason')], ['', [false, false, false], '']);
        // 止める前に出した、飛んでいるポーリングがあっても、再開後に次のポーリングを出せる（polling を戻す）。最初の tick ですぐ出る（lastPollAt を戻す）
        const w = makePanelEnv(source);
        w.server.handler = () => ({ hold: true });
        w.panel.start();
        await w.advance(60);
        eq('4b poll in flight', w.server.gets().length, 1);
        w.panel.stop();
        w.panel.start();
        await w.advance(50);
        eq('4b restart polls at the first tick', w.server.gets().length, 2);
    });

    // 5. 電源ボタン: 確認 → 送信 → 結果
    await guard('panel/press flow', async () => {
        const e = startPush(source, { state: 1, ch: 2, pwr: true });
        e.server.handler = () => okPower(9);
        e.click('kvm-btn-press');
        eq('5 confirm shown', [e.visible('kvm-confirm'), e.text('kvm-confirm-text'), e.server.posts().length], [true, 'PC 2 の電源ボタンを押しますか', 0]);
        eq('5 all buttons disabled while confirming', [e.acts(), e.chStates().every((c) => c[0] || c[1] === 'true')], [[true, true, true], true]);
        eq('5 focus on the safe button', [e.el('kvm-confirm-no')._focused, e.el('kvm-confirm-yes')._focused], [1, 0]);
        e.click('kvm-confirm-no');
        eq('5 cancelled', [e.visible('kvm-confirm'), e.server.posts().length, e.acts(), e.text('kvm-message')], [false, 0, [false, false, false], '取り消しました']);
        e.click('kvm-btn-press');
        e.click('kvm-confirm-yes');
        eq('5 sent once', e.server.posts().length, 1);
        const p = e.server.posts()[0];
        eq('5 request', [p.url, p.method, p.body, p.credentials, p.headers], ['/api/v1/power/press', 'POST', '{"channel":2}', 'same-origin', { 'Content-Type': 'application/json' }]);
        await flush();
        eq('5 accepted message', [e.text('kvm-message'), e.visible('kvm-confirm')], ['PC 2 の電源ボタン: 受理しました', false]);
        eq('5 waits for the op to show up', [e.text('kvm-reason'), e.acts(), e.chStates().every((c) => c[0] || c[1] === 'true')], ['操作の反映を待っています', [true, true, true], true]);
        // 実行中 → 完了
        e.push({ state: 4, ch: 2, opId: 9, kind: 2, result: 1 });
        eq('5 running', [e.text('kvm-reason'), e.acts()], ['ATX 実行中', [true, true, true]]);
        e.push({ state: 1, ch: 2, opId: 9, kind: 2, result: 2, cooldown: 3000 });
        eq('5 completed', [e.text('kvm-message'), e.text('kvm-reason'), e.visible('kvm-error')], ['PC 2 の電源ボタン: 完了', 'クールダウン 3 秒', false]);
        e.push({ state: 1, ch: 2, opId: 9, kind: 2, result: 2, cooldown: 0 });
        eq('5 buttons back', [e.text('kvm-reason'), e.acts()], ['', [false, false, false]]);
        await e.advance(7999);
        eq('5 message stays 8 s', e.text('kvm-message'), 'PC 2 の電源ボタン: 完了');
        await e.advance(1);
        eq('5 message expires at 8 s', [e.text('kvm-message'), e.visible('kvm-message')], ['', false]);
        eq('5 no violations', e.violations, []);
    });

    // 5b. リセット、中断、別の操作に押し出された、結果が見つからない
    await guard('panel/op tracking', async () => {
        // reset → aborted
        let e = startPush(source, { state: 1, ch: 3 });
        e.server.handler = () => ({ status: 202, body: { result: 'accepted', channel: 3, action: 'reset', op_id: 21 } });
        e.click('kvm-btn-reset');
        eq('5b reset confirm text', e.text('kvm-confirm-text'), 'PC 3 のリセットボタンを押しますか');
        e.click('kvm-confirm-yes');
        eq('5b reset request', [e.server.posts()[0].url, e.server.posts()[0].body], ['/api/v1/power/reset', '{"channel":3}']);
        await flush();
        e.push({ state: 4, ch: 3, opId: 21, kind: 3, result: 1 });
        e.push({ state: 3, ch: 1, opId: 21, kind: 3, result: 3 });
        eq('5b aborted', [e.text('kvm-error'), e.visible('kvm-error'), e.visible('kvm-message')], ['PC 3 のリセット: 中断', true, false]);
        // 完了を見ずに、別の操作の結果が出た（結果は不明）
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(30);
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        e.push({ state: 4, ch: 2, opId: 30, kind: 2, result: 1 });
        e.push({ state: 1, ch: 2, opId: 31, kind: 4, result: 2 });
        eq('5b replaced', e.text('kvm-message'), 'PC 2 の電源ボタン: 結果は不明です（その後、別の操作がありました）');
        // 同じ op_id でも kind が違えば、自分の操作ではない
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(40);
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        e.push({ state: 1, ch: 2, opId: 40, kind: 3, result: 2 });
        eq('5b same id, other kind: not mine', [e.text('kvm-message'), e.text('kvm-error')], ['PC 2 の電源ボタン: 受理しました', '']);
        await e.advance(3000);
        eq('5b gives up after 3 s', e.text('kvm-message'), 'PC 2 の電源ボタン: 結果を確認できませんでした');
        eq('5b gives up: buttons usable again', e.acts(), [false, false, false]);
        // 状態にまだ現れない間（2999 ms）は、ボタンを無効にしておく
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(50);
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        await e.advance(2999);
        e.push({ state: 1, ch: 2 });
        eq('5b 2999 ms: still waiting', [e.text('kvm-reason'), e.acts()], ['操作の反映を待っています', [true, true, true]]);
        // 返事より先に、状態に完了が出た
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ hold: true });
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        e.push({ state: 1, ch: 2, opId: 60, kind: 2, result: 2, cooldown: 5000 });
        e.server.posts()[0].release(okPower(60));
        await flush();
        eq('5b state before the reply', [e.text('kvm-message'), e.text('kvm-reason')], ['PC 2 の電源ボタン: 完了', 'クールダウン 5 秒']);
        // 返事に op_id が無い（追跡できない）
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ status: 202, body: { result: 'accepted', channel: 2, action: 'press' } });
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        eq('5b no op_id', [e.text('kvm-message'), e.text('kvm-reason'), e.acts()], ['PC 2 の電源ボタン: 受理しました（結果は追跡できません）', '', [false, false, false]]);
        for (const bad of [0, -1, 1.5, '9', null, 4294967296]) {
            e = startPush(source, { state: 1, ch: 2 });
            e.server.handler = () => ({ status: 202, body: { op_id: bad } });
            e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
            await flush();
            eq('5b bad op_id ' + JSON.stringify(bad), e.acts(), [false, false, false]);
        }
        // u32 の最大
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(4294967295);
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        eq('5b op_id max is tracked', e.text('kvm-reason'), '操作の反映を待っています');
        e.push({ state: 1, ch: 2, opId: 4294967295, kind: 2, result: 2 });
        eq('5b op_id max completes', e.text('kvm-message'), 'PC 2 の電源ボタン: 完了');
    });

    // 6. 強制断: 長押し（1.5 秒）と 2 段階の確認
    await guard('panel/force', async () => {
        const down = (e, o) => fire(e.el('kvm-btn-force'), 'pointerdown', Object.assign({ pointerId: 7, button: 0 }, o || {}));
        const up = (e, type) => fire(e.el('kvm-btn-force'), type || 'pointerup', { pointerId: 7 });
        let e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(70);
        down(e);
        eq('6 hold start', [e.visible('kvm-force-progress'), e.el('kvm-force-progress').value, e.text('kvm-message'), e.el('kvm-btn-force')._captured, e.acts()], [true, 0, 'PC 2 の強制断: 押し続けてください（離すと取り消します）', [7], [true, true, false]]);
        await e.advance(750);
        eq('6 progress 50', e.el('kvm-force-progress').value, 50);
        await e.advance(700); // 1450
        eq('6 1450: not sent', e.server.posts().length, 0);
        e.server.handler = () => ({ hold: true });
        await e.advance(50); // 1500
        eq('6 1500: sent', e.server.posts().length, 1);
        const p = e.server.posts()[0];
        eq('6 force request', [p.url, p.body, p.credentials, p.headers], ['/api/v1/power/force', '{"channel":2}', 'same-origin', { 'Content-Type': 'application/json' }]);
        eq('6 progress hidden, buttons disabled while sending', [e.visible('kvm-force-progress'), e.acts(), e.text('kvm-reason')], [false, [true, true, true], '送信中…']);
        up(e); // 送信後に離しても、何も起きない
        p.release(okPower(70));
        await flush();
        eq('6 release after send', [e.server.posts().length, e.text('kvm-message')], [1, 'PC 2 の強制断: 受理しました']);
        e.push({ state: 4, ch: 2, opId: 70, kind: 4, result: 1 });
        e.push({ state: 1, ch: 2, opId: 70, kind: 4, result: 2, cooldown: 3000 });
        eq('6 force completes (kind 4)', e.text('kvm-message'), 'PC 2 の強制断: 完了');
        await e.advance(3000);
        eq('6 not sent twice while held', e.server.posts().length, 1);
        // 途中で離す
        for (const type of ['pointerup', 'pointercancel', 'lostpointercapture', 'blur']) {
            e = startPush(source, { state: 1, ch: 2 });
            down(e);
            await e.advance(1000);
            up(e, type);
            eq('6 release by ' + type, [e.visible('kvm-force-progress'), e.text('kvm-message'), e.acts()], [false, '強制断を取り消しました（1.5 秒押し続けてください）', [false, false, false]]);
            await e.advance(5000);
            eq('6 no request after ' + type, e.server.posts().length, 0);
        }
        eq('6 cancel by release is not an error', e.visible('kvm-error'), false);
        // 右ボタンは無視
        e = startPush(source, { state: 1, ch: 2 });
        down(e, { button: 2 });
        await e.advance(2000);
        eq('6 right button ignored', [e.server.posts().length, e.visible('kvm-force-progress')], [0, false]);
        // 押している間に、表示中の PC が変わったら、取り消し
        e = startPush(source, { state: 1, ch: 2 });
        down(e);
        await e.advance(1000);
        e.push({ state: 1, ch: 3 });
        await e.advance(50);
        eq('6 channel changed during the hold', [e.visible('kvm-force-progress'), e.text('kvm-error'), e.acts()], [false, '表示中の PC が変わったので取り消しました。操作は実行していません', [false, false, false]]);
        await e.advance(3000);
        eq('6 not sent after the change', e.server.posts().length, 0);
        // 押している間に、操作できなくなったら、取り消し
        e = startPush(source, { state: 1, ch: 2 });
        down(e);
        await e.advance(1000);
        e.push({ state: 2, ch: 2 });
        await e.advance(600);
        eq('6 blocked during the hold', [e.text('kvm-error'), e.server.posts().length], ['操作できない状態になったので取り消しました。操作は実行していません', 0]);
        // 押し始めたときに無効なら、始まらない（ボタンは無効だが、イベントを直接送っても）
        e = startPush(source, { state: 2, ch: 2 });
        down(e);
        await e.advance(2000);
        eq('6 disabled: no hold', [e.server.posts().length, e.visible('kvm-force-progress')], [0, false]);
        // 送るチャンネルは、完了の時点の表示中の PC
        e = startPush(source, { state: 1, ch: 4 });
        e.server.handler = () => okPower(71);
        down(e);
        await e.advance(1500);
        eq('6 channel 4', e.server.posts()[0].body, '{"channel":4}');
        // タブが隠れたら取り消し
        e = startPush(source, { state: 1, ch: 2 });
        down(e);
        await e.advance(500);
        e.dom.doc.hidden = true;
        await e.advance(50);
        eq('6 hidden tab cancels', [e.visible('kvm-force-progress'), e.server.posts().length], [false, 0]);
        // 短いクリック（マウス）: 案内だけ
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-force', { detail: 1 });
        eq('6 plain click: hint only', [e.text('kvm-message'), e.visible('kvm-confirm'), e.server.posts().length], ['強制断は 1.5 秒押し続けてください', false, 0]);
        e.click('kvm-btn-force', { detail: undefined });
        eq('6 click without detail: hint only', [e.visible('kvm-confirm'), e.server.posts().length], [false, 0]);
        // 無効のとき、案内も出さない
        e = startPush(source, { state: 4, ch: 2 });
        e.click('kvm-btn-force', { detail: 1 });
        eq('6 click while blocked: no hint', [e.text('kvm-message'), e.server.posts().length], ['', 0]);
        // キーボード（click の detail が 0）: 2 段階の確認
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(72);
        e.click('kvm-btn-force', { detail: 0 });
        eq('6 keyboard: confirm', [e.visible('kvm-confirm'), e.text('kvm-confirm-text'), e.server.posts().length, e.visible('kvm-force-progress')], [true, 'PC 2 を強制断（電源ボタンの長押し）しますか', 0, false]);
        e.click('kvm-confirm-yes');
        eq('6 keyboard: sent after yes', [e.server.posts().length, e.server.posts()[0].url, e.server.posts()[0].body], [1, '/api/v1/power/force', '{"channel":2}']);
        // 2 段階: やめる
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-force', { detail: 0 });
        e.click('kvm-confirm-no');
        await e.advance(10000);
        eq('6 keyboard: no', e.server.posts().length, 0);
        // 無効なら、click(detail 0) でも確認は出ない
        e = startPush(source, { state: 4, ch: 2 });
        e.click('kvm-btn-force', { detail: 0 });
        eq('6 keyboard while blocked', [e.visible('kvm-confirm'), e.server.posts().length], [false, 0]);
        // contextmenu は止める
        e = startPush(source, { state: 1, ch: 2 });
        eq('6 contextmenu prevented', fire(e.el('kvm-btn-force'), 'contextmenu', {}).defaultPrevented, true);
        eq('6 no violations', e.violations, []);
    });

    // 7. 確認の取り消し: 時間切れ、Escape、表示中の PC が変わった、操作できなくなった
    await guard('panel/confirm cancel', async () => {
        let e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-press');
        await e.advance(7950);
        eq('7 7950: still asking', e.visible('kvm-confirm'), true);
        await e.advance(50);
        eq('7 8000: timeout', [e.visible('kvm-confirm'), e.text('kvm-error'), e.server.posts().length, e.acts()], [false, '確認の時間が切れたので取り消しました', 0, [false, false, false]]);
        // Escape
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-reset');
        fire(e.el('kvm-bar'), 'keydown', { key: 'a' });
        eq('7 other key keeps', e.visible('kvm-confirm'), true);
        fire(e.el('kvm-bar'), 'keydown', { key: 'Escape' });
        eq('7 Escape cancels', [e.visible('kvm-confirm'), e.text('kvm-message'), e.server.posts().length], [false, '取り消しました', 0]);
        // 確認の間に PC が変わった
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(80);
        e.click('kvm-btn-press');
        e.push({ state: 1, ch: 3 });
        await e.advance(50);
        eq('7 channel changed: cancelled by the tick', [e.visible('kvm-confirm'), e.text('kvm-error'), e.server.posts().length], [false, '表示中の PC が変わったので取り消しました。操作は実行していません', 0]);
        e.click('kvm-confirm-yes'); // 隠れたボタンを直接押しても、送らない
        eq('7 yes after the change sends nothing', e.server.posts().length, 0);
        // yes の瞬間に変わっていた（tick より先）
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-press');
        e.push({ state: 1, ch: 4 });
        e.click('kvm-confirm-yes');
        eq('7 yes right after the change sends nothing', [e.server.posts().length, e.text('kvm-error')], [0, '表示中の PC が変わったので取り消しました。操作は実行していません']);
        // 確認の間に操作できなくなった
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-press');
        e.push({ state: 1, ch: 2, cooldown: 4000 });
        e.click('kvm-confirm-yes');
        eq('7 blocked: nothing sent', [e.server.posts().length, e.text('kvm-error')], [0, '操作できない状態になったので取り消しました。操作は実行していません']);
        // 8 秒を過ぎた yes
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-press');
        e.sched.timers.length = 0; // tick を止めて、yes だけで時間切れを見る
        e.clock.t += 8000;
        e.click('kvm-confirm-yes');
        eq('7 late yes', [e.server.posts().length, e.text('kvm-error')], [0, '確認の時間が切れたので取り消しました']);
        // 入力が有効なときは、フォーカスを動かさない
        e = startPush(source, { state: 1, ch: 2 });
        e.input.enabled = true;
        e.click('kvm-btn-press');
        eq('7 input enabled: focus not moved', e.el('kvm-confirm-no')._focused, 0);
        // 確認の最中に、ほかの操作ボタンは無効
        e.click('kvm-btn-reset');
        e.click('kvm-ch-3');
        eq('7 other buttons ignored while confirming', [e.server.posts().length, e.text('kvm-confirm-text')], [0, 'PC 2 の電源ボタンを押しますか']);
    });

    // 8. 二重送信の防止、チャンネルの切替
    await guard('panel/double submit and select', async () => {
        let e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ hold: true });
        e.click('kvm-btn-press');
        e.click('kvm-confirm-yes');
        e.click('kvm-confirm-yes');
        e.click('kvm-btn-press');
        e.click('kvm-btn-reset');
        e.click('kvm-btn-force', { detail: 0 });
        e.click('kvm-ch-3');
        eq('8 only one request while pending', e.server.posts().length, 1);
        eq('8 buttons disabled while pending', [e.acts(), e.chStates().every((c) => c[0] || c[1] === 'true'), e.text('kvm-reason')], [[true, true, true], true, '送信中…']);
        e.server.posts()[0].release(okPower(5));
        await flush();
        eq('8 after the reply', e.server.posts().length, 1);
        // 切替
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ status: 202, body: { result: 'accepted', channel: 4, op_id: 8 } });
        e.click('kvm-ch-2');
        eq('8 current channel: nothing', e.server.posts().length, 0);
        e.click('kvm-ch-4');
        e.click('kvm-ch-4');
        e.click('kvm-ch-3');
        const p = e.server.posts();
        eq('8 select request', [p.length, p[0].url, p[0].body, p[0].credentials, p[0].headers], [1, '/api/v1/kvm/select', '{"channel":4}', 'same-origin', { 'Content-Type': 'application/json' }]);
        await flush();
        eq('8 select accepted', e.text('kvm-message'), 'PC 4 への切替: 受理しました');
        e.push({ state: 2, ch: 2, opId: 8, kind: 1, result: 1 });
        eq('8 switching', [e.text('kvm-reason'), e.chStates().every((c) => c[0] || c[1] === 'true')], ['切替中', true]);
        e.push({ state: 1, ch: 4, opId: 8, kind: 1, result: 2 });
        eq('8 switched', [e.text('kvm-message'), e.text('kvm-target'), e.acts()], ['PC 4 への切替: 完了', '表示中: PC 4', [false, false, false]]);
        // 同じチャンネルへの要求（すでにそのチャンネル）
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ status: 200, body: { result: 'already_selected', channel: 3 } });
        e.click('kvm-ch-3');
        await flush();
        eq('8 already selected', [e.text('kvm-message'), e.acts()], ['すでに PC 3 を表示中です', [false, false, false]]);
        // 切替の要求は、ATX ロック・クールダウン中でも出せる
        e = startPush(source, { state: 1, ch: 2, locked: true, cooldown: 5000 });
        e.server.handler = () => okPower(1);
        e.click('kvm-ch-1');
        eq('8 select while atx locked', e.server.posts()[0] && e.server.posts()[0].url, '/api/v1/kvm/select');
        // 切替できないとき（切替中）は、出さない
        e = startPush(source, { state: 2, ch: 2 });
        e.click('kvm-ch-1');
        e.click('kvm-ch-3');
        eq('8 select while switching', e.server.posts().length, 0);
        // 状態が分からない（unknown）ときも、切替は出さない
        e = startPush(source, { state: 0, ch: 0 });
        e.click('kvm-ch-3');
        eq('8 select while unknown', e.server.posts().length, 0);
        // 押した時点のチャンネルで送る（ボタンの押下の直前に切り替わっていた場合）
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(2);
        e.push({ state: 1, ch: 3 });
        e.click('kvm-btn-press');
        e.click('kvm-confirm-yes');
        eq('8 uses the channel at the time of the press', [e.text('kvm-confirm-text'), e.server.posts()[0].body], ['PC 3 の電源ボタンを押しますか', '{"channel":3}']);
        // 停止後の操作は無視
        e = startPush(source, { state: 1, ch: 2 });
        e.panel.stop();
        e.click('kvm-btn-press');
        e.click('kvm-ch-3');
        eq('8 stopped: ignored', [e.server.posts().length, e.visible('kvm-confirm')], [0, false]);
    });

    // 9. エラーの表示（WEB_API.md 7）と、そのあとの復帰
    await guard('panel/errors', async () => {
        const cases = [
            [{ status: 409, body: { error: 'channel_mismatch', active_channel: 3 } }, '表示中の PC が PC 3 に切り替わっています。操作は実行していません'],
            [{ status: 409, body: { error: 'busy' } }, '切替中または ATX 実行中のため、受け付けられません'],
            [{ status: 409, body: { error: 'unknown_state' } }, '表示中の PC が確定していないため、受け付けられません'],
            [{ status: 409, body: { error: 'atx_locked' } }, 'ATX がロック中のため、受け付けられません'],
            [{ status: 429, body: { error: 'cooldown' }, headers: { 'Retry-After': '12' } }, 'クールダウン中です。12 秒後にもう一度操作してください'],
            [{ status: 429, body: { error: 'cooldown' } }, 'クールダウン中です。しばらく待ってください'],
            [{ status: 503, body: { error: 'hw_fault' } }, 'ハードウェアのフォールトのため、操作できません'],
            [{ status: 503, body: { error: 'not_ready' } }, 'KVM ボードが未接続です'],
            [{ status: 400, body: { error: 'invalid_request' } }, '要求が不正です。操作は実行していません'],
            [{ status: 500, body: { error: 'internal_error' } }, '内部エラーが発生しました。操作は実行していません'],
            [{ net: true }, '通信に失敗しました。操作が実行されたかは不明です。状態を確認してください'],
            [{ status: 502, badJson: true }, '操作を受け付けられませんでした（HTTP 502）']
        ];
        for (const [reply, want] of cases) {
            for (const via of ['press', 'select']) {
                const e = startPush(source, { state: 1, ch: 2 });
                e.server.handler = () => reply;
                if (via === 'press') { e.click('kvm-btn-press'); e.click('kvm-confirm-yes'); } else e.click('kvm-ch-3');
                await flush();
                eq('9 ' + via + ' ' + JSON.stringify(reply), [e.text('kvm-error'), e.visible('kvm-error'), e.visible('kvm-message'), e.acts(), e.text('kvm-reason')], [want, true, false, [false, false, false], '']);
                eq('9 ' + via + ' one request, no retry', e.server.posts().length, 1);
                await e.advance(8000);
                eq('9 ' + via + ' error expires', [e.text('kvm-error'), e.visible('kvm-error')], ['', false]);
            }
        }
        // 401: 通知して止まる
        let e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ status: 401, body: { error: 'unauthorized' } });
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        eq('9 401 notifies', e.calls.unauthorized, 1);
        // force のエラーの後も、また操作できる
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ status: 409, body: { error: 'channel_mismatch', active_channel: 1 } });
        fire(e.el('kvm-btn-force'), 'pointerdown', { pointerId: 1, button: 0 });
        await e.advance(1500);
        await flush();
        fire(e.el('kvm-btn-force'), 'pointerup', { pointerId: 1 });
        eq('9 force mismatch', [e.text('kvm-error'), e.acts(), e.server.posts().length], ['表示中の PC が PC 1 に切り替わっています。操作は実行していません', [false, false, false], 1]);
        e.server.handler = () => okPower(1);
        fire(e.el('kvm-btn-force'), 'pointerdown', { pointerId: 1, button: 0 });
        await e.advance(1500);
        eq('9 force again', e.server.posts().length, 2);
    });

    // 9b. 細かい振る舞い（変異体で見つかった穴を、固定するテスト）
    await guard('panel/details', async () => {
        // 状態 API の 401 で停止しない埋め込みでも、状態は「取得できない」にならない。POST の 401 は、文を出す
        let e = makePanelEnv(source, { keepOnUnauthorized: true });
        e.server.handler = (req) => (e.server.gets().length === 1 ? { status: 200, body: baseStatus() } : { status: 401, body: { error: 'unauthorized' } });
        e.panel.start();
        await e.advance(600);
        eq('9b poll 401 does not mark the link as lost', [e.calls.unauthorized, e.text('kvm-reason')], [1, '']);
        e = startPush(source, { state: 1, ch: 2 }, { keepOnUnauthorized: true });
        e.server.handler = () => ({ status: 401, body: { error: 'unauthorized' } });
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        eq('9b POST 401 shows the message and notifies', [e.text('kvm-error'), e.calls.unauthorized], ['ログインの有効期限が切れました。ログインし直してください', 1]);
        // 状態 API は 200 だけを受け入れる
        e = makePanelEnv(source);
        e.server.handler = () => ({ status: 201, body: baseStatus() });
        e.panel.start();
        await e.advance(50);
        eq('9b status 201 is not accepted', [e.text('kvm-target'), e.text('kvm-reason')], ['表示中: —', '状態を取得しています…']);
        // 飛んでいる古いポーリングの応答が、再開後のポーリングの印を消さない
        e = makePanelEnv(source);
        e.server.handler = () => ({ hold: true });
        e.panel.start();
        await e.advance(60);
        e.panel.stop();
        e.panel.start();
        await e.advance(50);
        eq('9b restart: second poll in flight', e.server.gets().length, 2);
        e.server.gets()[0].release({ status: 200, body: baseStatus() }); // 古い応答
        await flush();
        await e.advance(600);
        eq('9b old reply does not allow a second poll at once', e.server.gets().length, 2);
        eq('9b old reply is not shown', e.text('kvm-target'), '表示中: —');
        // 不正な 0x83 は、生きている印にならない
        e = makePanelEnv(source);
        e.server.handler = () => ({ status: 200, body: baseStatus() });
        e.panel.start();
        e.panel.onWsOpen();
        await e.advance(50);
        const g0 = e.server.gets().length;
        for (let i = 0; i < 5; i++) { e.panel.onPush(new Uint8Array(11)); await e.advance(1000); }
        eq('9b malformed frames do not keep the push mode alive', e.server.gets().length > g0, true);
        // 開いた通知なしで 0x83 が届いても、push になる（止めて、また始めたとき）
        e = makePanelEnv(source);
        e.server.handler = () => ({ status: 200, body: baseStatus() });
        e.panel.start();
        e.push({ state: 1, ch: 3 });
        eq('9b push without an open notice', e.text('kvm-source'), 'リアルタイム');
        await e.advance(2500);
        eq('9b no polls', e.server.gets().length, 0);
        // 止めている間に届いた 0x83 は、画面に出さない
        e.panel.stop();
        e.push({ state: 1, ch: 4, pwr: true });
        eq('9b push while stopped is not shown', [e.text('kvm-target'), e.leds()], ['表示中: —', ['PWR LED: 不明', 'HDD LED: 不明']]);
        // チャンネルが変わったら、強調も移る
        e = startPush(source, { state: 1, ch: 2 });
        e.push({ state: 1, ch: 4 });
        eq('9b current class moves', [1, 2, 3, 4].map((n) => e.el('kvm-ch-' + n)._classes.has('kvm-ch-current')), [false, false, false, true]);
        // 通知の文は、見えるようにする
        e.server.handler = () => okPower(3);
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        eq('9b message is shown', [e.visible('kvm-message'), e.visible('kvm-error')], [true, false]);
        // 送信した時点の時刻から数える（0 秒からではない）
        e = startPush(source, { state: 1, ch: 2 });
        await e.advance(7000);
        e.server.handler = () => okPower(51);
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        await e.advance(1000);
        eq('9b the wait for the op counts from the accept time', [e.text('kvm-reason'), e.text('kvm-message')], ['操作の反映を待っています', 'PC 2 の電源ボタン: 受理しました']);
        // 電源の操作が 200 で返ったら、想定外として扱う（切替の already_selected ではない）
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ status: 200, body: { result: 'already_selected' } });
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        eq('9b power 200 is unexpected', e.text('kvm-error'), '操作を受け付けられませんでした（HTTP 200）');
        // 結果を待っている間は、操作を始めない（ボタンを直接押されても）
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => okPower(8);
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        e.click('kvm-btn-press');
        e.click('kvm-btn-reset');
        e.click('kvm-btn-force', { detail: 0 });
        e.click('kvm-ch-3');
        eq('9b waiting for the op: nothing starts', [e.visible('kvm-confirm'), e.server.posts().length], [false, 1]);
        // 状態を取得できないとき（リンク切れ）は、操作を始めない
        e = makePanelEnv(source);
        let ok = true;
        e.server.handler = () => (ok ? { status: 200, body: baseStatus() } : { net: true });
        e.panel.start();
        await e.advance(50);
        ok = false;
        await e.advance(500);
        eq('9b link lost', e.text('kvm-reason'), '状態を取得できません');
        e.click('kvm-btn-press');
        e.click('kvm-ch-3');
        eq('9b link lost: nothing starts', [e.visible('kvm-confirm'), e.server.posts().length], [false, 0]);
        // 古い通知は、操作の送信で消える（確認 → 実行、長押しの完了）
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ status: 409, body: { error: 'busy' } });
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        eq('9b old error shown', e.visible('kvm-error'), true);
        e.server.handler = () => ({ hold: true });
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        eq('9b old error cleared when a new request goes out', [e.visible('kvm-error'), e.text('kvm-error')], [false, '']);
        e = startPush(source, { state: 1, ch: 2 });
        e.server.handler = () => ({ status: 409, body: { error: 'busy' } });
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await flush();
        e.server.handler = () => ({ hold: true });
        fire(e.el('kvm-btn-force'), 'pointerdown', { pointerId: 1, button: 0 });
        await e.advance(1500);
        eq('9b old error cleared when the hold completes', [e.server.posts().length, e.visible('kvm-error')], [2, false]);
        // フォーカス: リセットの確認、強制断の 2 段階の確認
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-reset');
        eq('9b reset confirm focuses the safe button', [e.el('kvm-confirm-no')._focused, e.el('kvm-confirm-yes')._focused], [1, 0]);
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-force', { detail: 0 });
        eq('9b force confirm focuses the safe button', [e.el('kvm-confirm-no')._focused, e.el('kvm-confirm-yes')._focused], [1, 0]);
        // 確認の最中の、マウスのクリックの案内は出さない
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-press');
        e.click('kvm-btn-force', { detail: 1 });
        eq('9b no hint while confirming', [e.text('kvm-message'), e.visible('kvm-confirm')], ['', true]);
        // タブが隠れても、確認は残る（時間切れまで）。長押しの取り消しの文は、戻ったときに見える
        e = startPush(source, { state: 1, ch: 2 });
        e.click('kvm-btn-press');
        e.dom.doc.hidden = true;
        await e.advance(500);
        eq('9b hidden tab keeps the confirm', e.visible('kvm-confirm'), true);
        e = startPush(source, { state: 1, ch: 2 });
        fire(e.el('kvm-btn-force'), 'pointerdown', { pointerId: 1, button: 0 });
        await e.advance(300);
        e.dom.doc.hidden = true;
        await e.advance(50);
        e.dom.doc.hidden = false;
        eq('9b hidden cancel leaves a note', [e.text('kvm-message'), e.visible('kvm-error')], ['強制断を取り消しました（1.5 秒押し続けてください）', false]);
    });

    // 10. 表示の更新は、変わったときだけ（読み上げの繰り返しを避ける）
    await guard('panel/writes only on change', async () => {
        const e = startPush(source, { state: 1, ch: 2, pwr: true });
        await e.advance(1000);
        const w = ['kvm-reason', 'kvm-target', 'kvm-pwr-text', 'kvm-source'].map((id) => e.el(id)._writes);
        await e.advance(5000);
        eq('10 no rewrites while nothing changes', ['kvm-reason', 'kvm-target', 'kvm-pwr-text', 'kvm-source'].map((id) => e.el(id)._writes), w);
    });

    // 11. 安全: インラインのスタイル・innerHTML を使わない
    await guard('panel/no violations', async () => {
        const e = startPush(source, { state: 1, ch: 2, pwr: true });
        e.server.handler = () => okPower(3);
        e.click('kvm-btn-press'); e.click('kvm-confirm-yes');
        await e.advance(3000);
        eq('11 no DOM security violations', e.violations, []);
    });

    return problems;
}

// ================= (C) app.js 全体を、偽の環境で動かす =================
async function bootApp(source, opts) {
    opts = opts || {};
    const violations = [];
    const dom = makeDom(violations, false);
    const clock = { t: 0 };
    const sched = makeSched(clock);
    const server = makeServer();
    const winListeners = {};
    const sockets = [];
    const status = { value: { state: 'ready', authenticated: true } };
    const kvm = { value: { status: 200, body: baseStatus() } };
    class FakeWS {
        constructor(url) { this.url = url; this.readyState = 0; this.sent = []; this.closed = 0; sockets.push(this); }
        send(d) { this.sent.push(Array.from(new Uint8Array(d))); }
        close() { this.readyState = 3; this.closed++; }
    }
    FakeWS.OPEN = 1;
    server.handler = (req) => {
        if (req.url === '/api/v1/auth/status') return { status: 200, body: status.value };
        if (req.url === '/api/v1/kvm/status') return typeof kvm.value === 'function' ? kvm.value(req) : kvm.value;
        if (req.url === '/api/v1/iso') return { status: 200, body: { sd: { state: 'unmounted', total_bytes: null, free_bytes: null }, images: [], mounted: null, target: { locked: false, ejected_by_target: false }, chunk_size: 131072, hidden_images: 0, upload: null } };
        if (opts.post) return opts.post(req);
        return { status: 200, body: {} };
    };
    const ctx = {
        document: dom.doc,
        window: { addEventListener(t, fn) { (winListeners[t] = winListeners[t] || []).push(fn); }, confirm: () => true },
        location: { host: 'kvm.local', hostname: 'kvm.local', port: '' },
        WebSocket: FakeWS, TextEncoder,
        fetch: (url, init) => server.fetch(url, init),
        setTimeout: sched.setTimeout, clearTimeout: sched.clearTimeout, setInterval: sched.setInterval, clearInterval: sched.clearInterval,
        requestAnimationFrame() { return 1; },
        createImageBitmap: async () => ({ width: 1, height: 1, close() {} }),
        Date: { now: () => clock.t }, AbortController: FakeAbortController
    };
    vm.runInContext(source, vm.createContext(ctx), { filename: 'app.js' });
    dom.docListeners.DOMContentLoaded();
    await flush();
    await flush();
    const app = {
        dom, clock, sched, server, sockets, status, kvm, violations, winListeners,
        el: (id) => dom.byId[id],
        text: (id) => dom.byId[id]._text,
        ws: () => sockets.find((s) => /\/ws$/.test(s.url)),
        wsOpen() { const w = app.ws(); w.readyState = 1; w.onopen(); return w; },
        msg(bytes) { app.ws().onmessage({ data: Uint8Array.from(bytes).buffer }); },
        advance: (ms) => sched.advance(ms),
        gets: () => server.gets().length
    };
    return app;
}

async function checkApp(source) {
    const problems = [];
    const eq = mkEq(problems);
    const guard = async (name, fn) => {
        try { await fn(); } catch (e) { problems.push(name + ': threw ' + (e && e.stack ? e.stack.split('\n').slice(0, 3).join(' | ') : e)); }
    };

    // 1. 0x83 の結線と、ポーリングからの切り替え
    await guard('app/push wiring', async () => {
        const a = await bootApp(source);
        eq('1 dashboard shown, the panel starts polling', [a.dom.byId['view-dashboard']._classes.has('view-hidden'), a.sched.timers.length > 0], [false, true]);
        await a.advance(100);
        eq('1 first poll before /ws opens', [a.gets() >= 1, a.text('kvm-target'), a.text('kvm-source')], [true, '表示中: PC 2', '定期取得']);
        eq('1 the app gives the poll an abort signal', a.server.gets()[0].signal !== undefined, true);
        const w = a.wsOpen();
        a.msg([0x80]);
        eq('1 granted', [a.text('input-status'), w.url], ['入力: 有効', 'wss://kvm.local/ws']);
        a.msg(frame({ state: 1, ch: 3, pwr: true, hdd: true }));
        eq('1 0x83 updates the bar', [a.text('kvm-target'), a.text('kvm-source'), a.el('kvm-pwr').getAttribute('aria-label'), a.el('kvm-hdd').getAttribute('aria-label')], ['表示中: PC 3', 'リアルタイム', 'PWR LED: 点灯', 'HDD LED: 点灯']);
        const n = a.gets();
        for (let i = 0; i < 6; i++) { await a.advance(1000); a.msg(frame({ state: 1, ch: 3 })); }
        eq('1 no polling while pushes arrive', a.gets(), n);
        // 3 秒来なければ、ポーリング
        await a.advance(3000);
        eq('1 polling after 3 s of silence', a.gets() > n, true);
        eq('1 no violations', a.violations, []);
        // 長さが違う 0x83 は、無視（表示も、入力の状態も変わらない）
        a.msg(frame({ state: 1, ch: 4 }));
        const before = [a.text('kvm-target'), a.text('input-status'), a.text('usb-status')];
        a.msg(Array.from(frame({ state: 1, ch: 1 })).slice(0, 11));
        a.msg(Array.from(frame({ state: 1, ch: 1 })).concat([0]));
        a.msg([0x83]);
        eq('1 wrong length 0x83 ignored', [a.text('kvm-target'), a.text('input-status'), a.text('usb-status')], before);
    });

    // 2. 既存の 0x80〜0x82 の処理が変わらない（j）
    await guard('app/existing messages', async () => {
        const a = await bootApp(source);
        const w = a.wsOpen();
        eq('2 connecting text', a.text('input-status'), '入力: 接続中...');
        a.msg([0x80]);
        eq('2 0x80', a.text('input-status'), '入力: 有効');
        a.msg([0x82, 1]);
        eq('2 0x82 connected', a.text('usb-status'), 'ターゲット: 接続済み');
        a.msg([0x82, 0]);
        eq('2 0x82 disconnected', a.text('usb-status'), 'ターゲット: 未接続');
        a.msg([0x82]);
        eq('2 0x82 short ignored', a.text('usb-status'), 'ターゲット: 未接続');
        // 0x83 は、入力の状態に触れない
        a.msg(frame({ state: 1, ch: 2 }));
        eq('2 0x83 leaves input status', [a.text('input-status'), a.text('usb-status')], ['入力: 有効', 'ターゲット: 未接続']);
        // 入力を有効にして、キーが送られる（GRANTED のまま）
        a.dom.byId['video']._listeners.click.forEach((fn) => fn({}));
        (a.winListeners.keydown || []).forEach((fn) => fn({ code: 'KeyA', repeat: false, preventDefault() {} }));
        eq('2 keyboard still works after 0x83', w.sent, [[0x01, 0x04]]);
        (a.winListeners.keyup || []).forEach((fn) => fn({ code: 'KeyA', preventDefault() {} }));
        eq('2 key up', w.sent, [[0x01, 0x04], [0x02, 0x04]]);
        // 切断: 文言と、再接続の予約（1 秒）
        const nt = a.sched.timers.length;
        w.onclose();
        eq('2 close', [a.text('input-status'), a.text('usb-status'), a.sched.timers.length > nt, a.sched.timers.some((t) => t.every === 0 && t.at === a.clock.t + 1000)], ['入力: 未接続', 'ターゲット: 未接続', true, true]);
        await a.advance(1000);
        eq('2 reconnects', a.sockets.filter((s) => /\/ws$/.test(s.url)).length, 2);
        // 切れている間は、ポーリング
        const g = a.gets();
        await a.advance(500);
        eq('2 polls while /ws is down', a.gets() > g, true);
        // DENIED（他の端末が操作中）
        const b = await bootApp(source);
        const w2 = b.wsOpen();
        b.msg(frame({ state: 1, ch: 3 }));
        b.msg([0x81, 1]);
        eq('2 denied 1', [b.text('input-status'), w2.closed], ['入力: 他の端末が操作中', 1]);
        const ws2 = b.sockets.length;
        await b.advance(20000);
        eq('2 no reconnect after denied', b.sockets.filter((s) => /\/ws$/.test(s.url)).length, 1);
        void ws2;
        const c = await bootApp(source);
        c.wsOpen();
        c.msg([0x81, 2]);
        eq('2 denied 2', c.text('input-status'), '入力: 拒否されました');
        const d = await bootApp(source);
        d.wsOpen();
        d.msg([0x81]);
        eq('2 denied without reason: no change', d.text('input-status'), '入力: 接続中...');
    });

    // 3. DENIED のとき、ポーリングで動く
    await guard('app/denied falls back to polling', async () => {
        const a = await bootApp(source);
        a.wsOpen();
        a.msg(frame({ state: 1, ch: 3 }));
        a.kvm.value = { status: 200, body: Object.assign(baseStatus(), { active_channel: 1 }) };
        eq('3 before denied: push', a.text('kvm-target'), '表示中: PC 3');
        const n = a.gets();
        a.msg([0x81, 1]);
        await a.advance(50);
        eq('3 poll right after denied', a.gets(), n + 1);
        eq('3 polled value shown', [a.text('kvm-target'), a.text('kvm-source')], ['表示中: PC 1', '定期取得']);
        await a.advance(5000);
        eq('3 keeps polling', a.gets() >= n + 10, true);
        // 状態 API が 503 not_ready: 遅いポーリング、未接続の表示
        a.kvm.value = { status: 503, body: { error: 'not_ready' } };
        await a.advance(600);
        eq('3 not ready shown', a.text('kvm-reason'), 'KVM ボードが未接続です');
        const m = a.gets();
        await a.advance(1900);
        eq('3 not ready: every 2 s', a.gets() - m <= 1, true);
    });

    // 4. 401 とログアウト: パネルを止める
    await guard('app/unauthorized', async () => {
        const a = await bootApp(source);
        a.wsOpen();
        await a.advance(100);
        const g = a.gets();
        a.status.value = { state: 'ready', authenticated: false };
        a.kvm.value = { status: 401, body: { error: 'unauthorized' } };
        a.advance(0);
        await a.advance(5000);
        eq('4 401: the poll stops and the login view is shown', [a.dom.byId['view-login']._classes.has('view-hidden'), a.dom.byId['view-dashboard']._classes.has('view-hidden'), a.gets() <= g + 2], [false, true, true]);
        const g2 = a.gets();
        await a.advance(5000);
        eq('4 stopped for good', a.gets(), g2);
        // ログアウトのボタン
        const b = await bootApp(source);
        b.wsOpen();
        await b.advance(100);
        b.status.value = { state: 'ready', authenticated: false };
        (b.el('btn-logout')._listeners.click || []).forEach((fn) => fn({ preventDefault() {} }));
        await b.advance(100);
        const g3 = b.gets();
        await b.advance(5000);
        eq('4 logout: the panel stops', [b.dom.byId['view-dashboard']._classes.has('view-hidden'), b.gets()], [true, g3]);
        // 再ログインで、また動く
        b.status.value = { state: 'ready', authenticated: true };
        (b.el('form-login')._listeners.submit || []).forEach((fn) => fn({ preventDefault() {} }));
        for (let i = 0; i < 10; i++) await b.advance(100);
        eq('4 login again: the panel runs', b.gets() > g3, true);
        // 操作の応答が 401
        const c = await bootApp(source, { post: () => ({ status: 401, body: { error: 'unauthorized' } }) });
        c.wsOpen();
        c.msg(frame({ state: 1, ch: 2 }));
        c.el('kvm-btn-press')._listeners.click.forEach((fn) => fn({}));
        c.el('kvm-confirm-yes')._listeners.click.forEach((fn) => fn({}));
        await c.advance(100);
        c.status.value = { state: 'ready', authenticated: false };
        await c.advance(1500);
        eq('4 POST 401: back to login', c.dom.byId['view-login']._classes.has('view-hidden'), false);
    });

    // 5. バーの操作が、アプリの中で、期待どおりの要求になる
    await guard('app/power through the app', async () => {
        const a = await bootApp(source, { post: (req) => ({ status: 202, body: { result: 'accepted', channel: 2, action: 'press', op_id: 5 } }) });
        a.wsOpen();
        a.msg([0x80]);
        a.msg(frame({ state: 1, ch: 2 }));
        a.el('kvm-btn-press')._listeners.click.forEach((fn) => fn({}));
        a.el('kvm-confirm-yes')._listeners.click.forEach((fn) => fn({}));
        await a.advance(10);
        const p = a.server.posts().filter((r) => /power|kvm/.test(r.url));
        eq('5 request through the app', [p.length, p[0].url, p[0].body, p[0].credentials, p[0].headers], [1, '/api/v1/power/press', '{"channel":2}', 'same-origin', { 'Content-Type': 'application/json' }]);
        eq('5 key input is not sent by a button press', a.ws().sent, []);
        eq('5 no violations', a.violations, []);
        // 入力が有効なとき、確認の「やめる」にフォーカスを移さない（キーボードは、ターゲットへ行く）
        const b = await bootApp(source);
        b.wsOpen();
        b.msg([0x80]);
        b.msg(frame({ state: 1, ch: 2 }));
        b.dom.byId['video']._listeners.click.forEach((fn) => fn({}));
        b.el('kvm-btn-press')._listeners.click.forEach((fn) => fn({}));
        eq('5 input enabled: no focus move', b.el('kvm-confirm-no')._focused, 0);
        const c = await bootApp(source);
        c.wsOpen();
        c.msg(frame({ state: 1, ch: 2 }));
        c.el('kvm-btn-press')._listeners.click.forEach((fn) => fn({}));
        eq('5 input disabled: focus moves to the safe button', c.el('kvm-confirm-no')._focused, 1);
    });
    return problems;
}

// ================= (D) 静的な検査 =================
function checkFiles(source) {
    const problems = [];
    const html = fs.readFileSync(INDEX_HTML, 'utf8');
    const css = fs.readFileSync(APP_CSS, 'utf8');
    const infos = parseIndexHtml(html);
    const ids = ['kvm-bar', 'kvm-target', 'kvm-source', 'kvm-ch-1', 'kvm-ch-2', 'kvm-ch-3', 'kvm-ch-4', 'kvm-pwr', 'kvm-pwr-text', 'kvm-hdd', 'kvm-hdd-text',
        'kvm-btn-press', 'kvm-btn-reset', 'kvm-btn-force', 'kvm-force-progress', 'kvm-confirm', 'kvm-confirm-text', 'kvm-confirm-yes', 'kvm-confirm-no',
        'kvm-reason', 'kvm-message', 'kvm-error', 'kvm-anomaly', 'kvm-note'];
    for (const id of ids) if (!infos[id]) problems.push('index.html lacks #' + id);
    if (problems.length) return problems;
    for (const id of ['kvm-ch-1', 'kvm-ch-2', 'kvm-ch-3', 'kvm-ch-4', 'kvm-btn-press', 'kvm-btn-reset', 'kvm-btn-force', 'kvm-confirm-yes', 'kvm-confirm-no']) {
        if (infos[id].tag !== 'button') problems.push('#' + id + ' must be a button');
        if (!/\stype="button"/.test(infos[id].attrs)) problems.push('#' + id + ' must have type="button"');
    }
    for (const id of ['kvm-ch-1', 'kvm-ch-2', 'kvm-ch-3', 'kvm-ch-4', 'kvm-btn-press', 'kvm-btn-reset', 'kvm-btn-force']) {
        if (!/\sdisabled(\s|$)/.test(infos[id].attrs)) problems.push('#' + id + ' must start disabled (no operation before the first state)');
    }
    for (const id of ['kvm-confirm', 'kvm-force-progress', 'kvm-message', 'kvm-error', 'kvm-anomaly']) {
        if (!infos[id].classes.includes('kvm-hidden')) problems.push('#' + id + ' must start hidden');
    }
    for (let n = 1; n <= 4; n++) {
        const a = infos['kvm-ch-' + n].attrs;
        if (!new RegExp('aria-label="PC ' + n + ' に切り替える"').test(a)) problems.push('#kvm-ch-' + n + ' needs an aria-label');
        if (!/aria-current="false"/.test(a)) problems.push('#kvm-ch-' + n + ' starts with aria-current="false"');
        if (infos['kvm-ch-' + n].tag !== 'button' || html.indexOf('>' + n + '</button>', html.indexOf('id="kvm-ch-' + n + '"')) < 0) problems.push('#kvm-ch-' + n + ' shows its number');
    }
    for (const id of ['kvm-pwr', 'kvm-hdd']) {
        if (!/role="img"/.test(infos[id].attrs) || !/aria-label="[^"]+: 不明"/.test(infos[id].attrs)) problems.push('#' + id + ' needs role="img" and an aria-label (unknown at the start)');
        if (!infos[id].classes.includes('kvm-led-unknown')) problems.push('#' + id + ' starts unknown');
    }
    if (!/role="status"[^>]*aria-live="polite"/.test(infos['kvm-reason'].attrs)) problems.push('#kvm-reason must be a polite status');
    if (!/role="status"[^>]*aria-live="polite"/.test(infos['kvm-message'].attrs)) problems.push('#kvm-message must be a polite status');
    if (!/role="alert"/.test(infos['kvm-error'].attrs)) problems.push('#kvm-error must be role="alert"');
    if (!/aria-hidden="true"/.test(infos['kvm-pwr-text'].attrs) || !/aria-hidden="true"/.test(infos['kvm-hdd-text'].attrs)) problems.push('the visible LED words are aria-hidden (the dot has the aria-label)');
    // 注意: LED の極性は暫定（文字と title）
    if (!/>LED の極性は暫定</.test(html) || !/id="kvm-note"[^>]*title="[^"]*暫定[^"]*"/.test(html)) problems.push('the LED polarity notice (text and title) must be always present');
    if (!/title="[^"]*1\.5 秒[^"]*"/.test(infos['kvm-btn-force'].attrs)) problems.push('the force button needs a title that says how long to hold');
    // 場所: ツールバーの後、映像の前
    const iBar = html.indexOf('class="bar"');
    const iKvm = html.indexOf('id="kvm-bar"');
    const iWrap = html.indexOf('id="video-wrap"');
    if (!(iBar >= 0 && iBar < iKvm && iKvm < iWrap)) problems.push('#kvm-bar must sit between the toolbar and the video');
    // インライン: スタイル、on* 属性
    const kvmHtml = html.slice(iKvm, iWrap);
    if (/\sstyle\s*=/.test(kvmHtml)) problems.push('the bar must not use style attributes');
    if (/\son[a-z]+\s*=/.test(kvmHtml)) problems.push('the bar must not use on* attributes');
    if (/<script|<style|javascript:/i.test(kvmHtml)) problems.push('the bar must not contain scripts or styles');

    // CSS
    if (!/\.kvm-hidden \{[^}]*display:\s*none\s*!important/.test(css)) problems.push('.kvm-hidden must hide with !important');
    if (!/#view-dashboard\.is-fullscreen \.kvm-bar \{[^}]*display:\s*none/.test(css)) problems.push('the bar is hidden in full screen');
    if (!/\.kvm-bar \{[^}]*flex-wrap:\s*wrap/.test(css)) problems.push('.kvm-bar must wrap on a narrow window');
    if (!/\.kvm-bar button \{[^}]*min-inline-size:\s*32px[^}]*min-block-size:\s*32px/.test(css)) problems.push('.kvm-bar buttons need a touch size');
    for (const c of ['kvm-led-on', 'kvm-led-off', 'kvm-led-unknown', 'kvm-ch-current', 'kvm-error', 'kvm-confirm', 'kvm-progress']) {
        if (css.indexOf('.' + c) < 0) problems.push('app.css lacks .' + c);
    }
    if (!/@media \(max-width: 480px\) \{[^@]*\.kvm-/.test(css)) problems.push('the bar has a rule for narrow (phone) windows');
    if (/\.kvm-[^{]*\{[^}]*(innerHTML|url\(|@import)/.test(css)) problems.push('bar CSS must not load anything');

    // app.js
    const block = source.slice(source.indexOf('// ==== KVM panel (begin) ===='), source.indexOf('// ==== KVM panel (end) ===='));
    if (/innerHTML|outerHTML|insertAdjacentHTML|document\.write|\beval\(|Function\(|console\./.test(block)) problems.push('the KVM panel must not use HTML injection, eval or the console');
    if (/\.style\b|style\s*=/.test(block)) problems.push('the KVM panel must not touch styles');
    if (/https?:\/\/|wss?:\/\//.test(block)) problems.push('the KVM panel must not hardcode URLs');
    if (/window\.confirm|\bconfirm\(|\balert\(|\bprompt\(/.test(block)) problems.push('the KVM panel must not use browser dialogs');
    if (/localStorage|sessionStorage|document\.cookie/.test(block)) problems.push('the KVM panel must not store anything');
    const fetches = block.match(/\.fetch\(([^,)]*)/g) || [];
    if (fetches.length !== 2 || fetches.some((f) => !/\.fetch\(url$/.test(f))) problems.push('the KVM panel calls fetch only as deps.fetch(url, init), twice (status, action): ' + JSON.stringify(fetches));
    if (block.split("credentials: 'same-origin'").length - 1 !== 2) problems.push("both requests must send credentials: 'same-origin'");
    if (block.split("'Content-Type': 'application/json'").length - 1 !== 1) problems.push('the POST must send Content-Type: application/json');
    if (!/method: 'POST'/.test(block)) problems.push('the action request must be a POST');
    // 結線
    for (const [name, re] of [
        ['the 0x83 message is passed to the panel', /else if \(type === 0x83\) \{\s*kvm\.onPush\(data\);/],
        ['/ws open is passed on', /kvm\.onWsOpen\(\);/], ['DENIED is passed on', /kvm\.onWsDenied\(\);/],
        ['/ws close is passed on (twice: close and disconnect)', /kvm\.onWsClosed\(\);[\s\S]*kvm\.onWsClosed\(\);/],
        ['the panel starts with the dashboard (before the video box is fitted)', /kvm\.start\(\);[^\n]*\n\s*updateVideoLayout\(\);\s*iso\.start\(\);/], ['the panel stops with the other views', /paste\.stop\(\);\s*kvm\.stop\(\);/],
        ['a 401 stops the panel and looks at the status again', /onUnauthorized: \(\) => \{[^}]*kvm\.stop\(\);\s*setTimeout\(fetchStatus, 1000\);/],
        ['the clock does not depend on wall-clock jumps', /now: KvmPanel\.makeClock\(\(\) => Date\.now\(\)\)/]
    ]) {
        if (!re.test(source)) problems.push('wiring: ' + name);
    }
    // 既存の 0x80〜0x82 の枝が残っている
    for (const re of [/if \(type === 0x80\) \{\s*inputGranted = true;/, /else if \(type === 0x81\) \{/, /else if \(type === 0x82\) \{/]) {
        if (!re.test(source)) problems.push('the existing message branch is gone: ' + re);
    }
    // 新しい visibilitychange / keydown を、document と window に足していない（既存の仕組みを置き換えない）
    if (/addEventListener\('visibilitychange'/.test(block) || /addEventListener\('keydown'/.test(block.replace(/ui\.bar\.addEventListener\('keydown'/, ''))) problems.push('the panel must not add document or window listeners');
    return problems;
}

async function checkAll(source) {
    let pure = [];
    try { pure = checkPure(source); } catch (e) { pure = ['pure threw: ' + (e && e.stack ? e.stack.split('\n').slice(0, 3).join(' | ') : e)]; }
    let files = [];
    try { files = checkFiles(source); } catch (e) { files = ['files threw: ' + (e && e.message)]; }
    let panel = [];
    try { panel = await checkPanel(source); } catch (e) { panel = ['panel threw: ' + (e && e.message)]; }
    let app = [];
    try { app = await checkApp(source); } catch (e) { app = ['app threw: ' + (e && e.message)]; }
    return pure.concat(files, panel, app);
}

module.exports = { checkAll, extractKvmPanel };

if (require.main === module) {
    (async () => {
        const source = fs.readFileSync(APP_JS, 'utf8');
        let status = 0;
        const problems = await checkAll(source);
        problems.slice(0, 60).forEach((p) => console.log('FAIL:', p));
        if (problems.length > 60) console.log('... and ' + (problems.length - 60) + ' more');
        if (problems.length) status = 1;
        else console.log('kvm panel ok (' + checkPure.cases + ' pure cases, panel / app scenarios, static checks)');

        if (process.argv.includes('--mutations')) {
            const { mutantList, EQUIVALENT } = require('./kvm_panel_mutants.js');
            const list = mutantList();
            const only = process.argv.filter((a) => /^--only=/.test(a)).map((a) => a.slice(7)).join(',').split(',').filter(Boolean);
            let killed = 0, survived = 0, equivalent = 0, nomatch = 0;
            const run = list.filter((m) => only.length === 0 || only.indexOf(m.id) >= 0);
            for (const m of run) {
                const count = source.split(m.from).length - 1;
                if (count !== 1) {
                    console.log('NOMATCH  ' + m.id + ' (' + count + ' matches) ' + m.desc);
                    nomatch++;
                    continue;
                }
                const mutated = source.replace(m.from, () => m.to);
                const found = (await checkAll(mutated)).length > 0;
                const eqv = Object.prototype.hasOwnProperty.call(EQUIVALENT, m.id);
                if (eqv) {
                    if (found) { killed++; console.log('KILLED   ' + m.id + ' ' + m.desc + '  (marked equivalent, but killed: remove the mark)'); status = 1; }
                    else { equivalent++; console.log('EQUIV    ' + m.id + ' ' + m.desc + '  -- ' + EQUIVALENT[m.id]); }
                } else if (found) { killed++; console.log('KILLED   ' + m.id + ' ' + m.desc); }
                else { survived++; console.log('SURVIVED ' + m.id + ' ' + m.desc); }
            }
            console.log(run.length + ' mutants: ' + killed + ' killed, ' + equivalent + ' equivalent, ' + survived + ' survived, ' + nomatch + ' no-match');
            if (survived || nomatch) status = 1;
        }
        process.exit(status);
    })();
}
