#!/usr/bin/env python3
"""kvm_api.c と kvm_api_ws_event.c と http_guard.c(KVM 追加分) に 1 か所ずつ変更(ミュータント)を入れて、再ビルドし、関連する全テストが落ちることを確認する。
結果は docs/KVM_API_TESTS.md の表。ミュータントの定義は kvm_api_mutants.py(同じディレクトリ)。
使い方:
  python3 tools/test/mutate_kvm_api.py <repo> <workdir> tools/test/kvm_api_mutants.py <out.json> [id ...]
repo の components/ と test/ を workdir にコピーして使う(repo は変更しない)。Unity の取得にネットワークが要る。
対象のソースを変えたら、ミュータントの old 文字列(1 回だけ現れる文字列)も更新する(合わないと BAD EDIT で止まる)。"""
import json, os, re, shutil, subprocess, sys, importlib.util


def check_workdir(repo, *paths):
    """作業先(paths)が repo と同じ、repo を内包する、または repo の内側なら、何も消さずにエラーで終了する
    (repo は変更しない)。シンボリックリンクは realpath で解決して比べる。rmtree / cmake の前に呼ぶこと。"""
    repo = os.path.realpath(repo)
    for p in paths:
        p = os.path.realpath(p)
        common = os.path.commonpath([p, repo])
        if common == p or common == repo:
            print(f"ERROR: work path {p} overlaps the repo {repo}; refusing to delete or write anything", file=sys.stderr)
            sys.exit(2)


def sh(cmd, **kw):
    """cmd は引数のリスト(シェルを通さない。空白を含むパスでも動く)。実行ファイルがなければ終了コード 127。"""
    try:
        return subprocess.run(cmd, capture_output=True, text=True, **kw)
    except FileNotFoundError as e:
        return subprocess.CompletedProcess(cmd, 127, "", str(e))


repo, work, mfile, outp = sys.argv[1:5]
only = set(sys.argv[5:])
spec = importlib.util.spec_from_file_location("mutants", mfile)
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
MUTANTS = mod.MUTANTS

KVM_API_TESTS = ["test_kvm_api_parse", "test_kvm_api_format", "test_kvm_api_handle", "test_kvm_api_integration",
                 "test_kvm_api_gate", "test_kvm_api_fuzz"]
GUARD_TESTS = ["test_decide", "test_decide_kvm", "test_kvm_api_gate", "test_kvm_api_integration"]
# kvm_api_ws_event.c(/ws の 0x83 KVM_STATE のエンコーダ)は、自分のテストだけで殺す(JSON との整合のテストも、その中にある)
WS_EVENT_TESTS = ["test_kvm_api_ws_event"]
TESTS_FOR = {
    "components/kvm_api/kvm_api.c": KVM_API_TESTS,
    "components/kvm_api/kvm_api_ws_event.c": WS_EVENT_TESTS,
    "components/http_guard/http_guard.c": GUARD_TESTS,
}

work = os.path.realpath(work)
src_tree = os.path.join(work, "repo")
build = os.path.join(work, "build")
check_workdir(repo, src_tree, build)  # 何も消す前に確認する
if os.path.exists(src_tree):
    shutil.rmtree(src_tree)
if os.path.exists(build):
    # copytree は更新時刻を保つので、前回の実行のビルド(ミュータント入りのオブジェクト)が「新しい」と判定されて残らないよう、毎回作り直す
    shutil.rmtree(build)
os.makedirs(src_tree)
for d in ("components", "test"):
    shutil.copytree(os.path.join(repo, d), os.path.join(src_tree, d))
ORIG = {f: open(os.path.join(src_tree, f)).read() for f in TESTS_FOR}


r = sh(["cmake", "-S", os.path.join(src_tree, "test", "host"), "-B", build])
if r.returncode:
    print(r.stdout, r.stderr)
    sys.exit(1)


def build_and_run(tests):
    b = sh(["cmake", "--build", build, "-j8", "--target", *tests])
    if b.returncode != 0:
        return "build_error", [], [(b.stdout[-800:] + b.stderr[-800:])]
    failed, names = [], []
    for t in tests:
        try:
            p = sh([os.path.join(build, t)], timeout=120)
        except subprocess.TimeoutExpired:
            failed.append(t)
            names.append(t + ":timeout")
            continue
        bad = p.returncode != 0 or ":FAIL" in p.stdout or "runtime error" in p.stderr or "AddressSanitizer" in p.stderr
        if bad:
            failed.append(t)
            found = False
            for line in p.stdout.splitlines():
                m = re.match(r".*:(\w+):FAIL", line)
                if m:
                    names.append(m.group(1))
                    found = True
            if not found:
                names.append(t + ":crash/rc=%d" % p.returncode)
    return ("killed" if failed else "survived"), failed, names


def restore(f):
    open(os.path.join(src_tree, f), "w").write(ORIG[f])


for f, tests in TESTS_FOR.items():
    st, failed, names = build_and_run(tests)
    print("baseline", f, st, failed, names, flush=True)
    if st != "survived":
        print("baseline must pass")
        sys.exit(1)

results = []
for m in MUTANTS:
    if only and m["id"] not in only:
        continue
    f = m["file"]
    text = ORIG[f]
    bad = False
    for old, new in m["edits"]:
        if text.count(old) != 1:
            print("BAD EDIT", m["id"], text.count(old), repr(old[:80]), flush=True)
            bad = True
            break
        text = text.replace(old, new)
    if bad:
        continue
    if text == ORIG[f]:
        print("NO-OP", m["id"], flush=True)
        continue
    open(os.path.join(src_tree, f), "w").write(text)
    st, failed, names = build_and_run(TESTS_FOR[f])
    results.append({"id": m["id"], "file": f, "desc": m["desc"], "status": st, "failed_exes": failed,
                    "failing_tests": names[:6]})
    print(f'{m["id"]:5} {st:11} {m["desc"][:72]}  -> {",".join(names[:2]) if st != "survived" else ""}', flush=True)
    restore(f)

json.dump(results, open(outp, "w"), ensure_ascii=False, indent=1)
print("run:", len(results), "killed:", sum(r["status"] == "killed" for r in results),
      "survived:", sum(r["status"] == "survived" for r in results),
      "build_error:", sum(r["status"] == "build_error" for r in results))
