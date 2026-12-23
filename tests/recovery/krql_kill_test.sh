#!/bin/sh
# 실행 중인 krql을 SIGKILL로 끝내기를 되풀이하고, 확정됐다고 출력한 변경이 모두 남았는지 본다.
# 사용법: krql_kill_test.sh <krql> <krql-wal>
set -u
krql=$1
krql_wal=$2
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
# Git Bash의 /tmp를 Windows 프로그램도 아는 경로로 바꾼다.
if command -v cygpath > /dev/null; then dir=$(cygpath -m "$dir"); fi
failed=0
recovered=0

"$krql" --create "$dir/db" > /dev/null || exit 1
echo '테이블 [표]를 생성 ([번호] 정수 기본키, [짝] 정수);' | "$krql" "$dir/db" > /dev/null || exit 1

next=1
round=1
while [ $round -le 12 ]; do
    # 한 문장짜리 확정과, 두 행을 함께 넣는 트랜잭션을 번갈아 실행한다.
    awk -v n=$next 'BEGIN { for (i = 0; i < 1500; i++) {
        printf "[표]에 (%d, 0)을 삽입;\n시작;\n[표]에 (%d, 1)을 삽입;\n[표]에 (%d, 1)을 삽입;\n확정;\n", n, n+1, n+2
        n += 3 } }' > "$dir/in"
    "$krql" --buffer-pages 16 --wal-limit 1 "$dir/db" < "$dir/in" > "$dir/out" 2> "$dir/err" &
    pid=$!
    # 컴퓨터가 느려도 확정이 어느 정도 일어난 뒤에 끝내도록 출력된 줄 수를 기다린다.
    tries=0
    while [ "$(wc -l < "$dir/out")" -lt $((round * 37)) ] && [ $tries -lt 2000 ]; do
        sleep 0.01
        tries=$((tries + 1))
    done
    kill -9 $pid 2> /dev/null
    wait $pid 2> /dev/null

    "$krql_wal" "$dir/db" > "$dir/dump"
    [ $? -le 1 ] || { echo "실패: krql-wal이 WAL을 읽지 못함"; failed=1; }

    # 출력된 `1행 삽입`과 `트랜잭션 확정`으로 확정된 마지막 번호를 구한다.
    promised=$(awk -v n=$next '
        /^트랜잭션 시작/ { inside = 1 }
        /^트랜잭션 확정/ { inside = 0; last = n - 1 }
        /^1행 삽입/ { n++; if (!inside) last = n - 1 }
        BEGIN { last = n - 1 }
        END { print last }' "$dir/out")
    echo '[표]에서 모든 행을 조회;' | "$krql" "$dir/db" > "$dir/rows" 2> "$dir/err" ||
        { echo "실패: 다시 열지 못함"; cat "$dir/err"; exit 1; }
    grep -q '^복구: ' "$dir/err" && recovered=$((recovered + 1))
    # 번호는 1부터 빠짐없이 이어지고, 함께 넣은 두 행은 둘 다 있거나 둘 다 없어야 한다.
    awk -F' [|] ' '/^[0-9]+ [|]/ { print $1, $2 }' "$dir/rows" | sort -n > "$dir/sorted"
    awk -v promised=$promised '
        $1 != NR { print "실패: " NR "번 행이 없음"; bad = 1; exit }
        { pairs += $2; last = $1 }
        END { if (bad) exit 1
              if (last + 0 < promised) { print "실패: 확정한 " promised "번이 없음 (마지막 " last ")"; exit 1 }
              if (pairs % 2) { print "실패: 트랜잭션이 절반만 남음"; exit 1 } }' "$dir/sorted" || failed=1
    next=$(($(wc -l < "$dir/sorted") + 1))
    round=$((round + 1))
done

[ $next -gt 100 ] || { echo "실패: 확정한 행이 너무 적음 ($next)"; failed=1; }
[ $recovered -gt 5 ] || { echo "실패: 복구가 거의 일어나지 않음 ($recovered)"; failed=1; }
echo "행 $((next - 1))개, 복구 ${recovered}번"
exit $failed
