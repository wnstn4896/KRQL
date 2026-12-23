#!/bin/sh
# krql의 인자, 출력, 종료 코드를 확인한다. 사용법: krql_test.sh <krql> <krql-wal> <krql-check>
set -u
bin=$1
wal_bin=$2
check_bin=$3
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
# Git Bash의 /tmp를 Windows 프로그램도 아는 경로로 바꾼다.
if command -v cygpath > /dev/null; then dir=$(cygpath -m "$dir"); fi
failed=0

# check 이름 기대종료코드 기대stdout 기대stderr의시작 (실제 결과는 $code, $dir/out, $dir/err)
check() {
    ok=1
    [ "$code" = "$2" ] && [ "$(cat "$dir/out")" = "$3" ] || ok=0
    case "$(cat "$dir/err")" in
        "") [ -z "$4" ] || ok=0 ;;
        "$4"*) [ -n "$4" ] || ok=0 ;;
        *) ok=0 ;;
    esac
    if [ $ok = 0 ]; then
        echo "실패: $1 (종료 코드 $code, 기대 $2)"
        echo "stdout: $(cat "$dir/out")"
        echo "stderr: $(cat "$dir/err")"
        failed=1
    fi
}

run() { "$bin" "$@" > "$dir/out" 2> "$dir/err"; code=$?; }

run "$dir/none" < /dev/null
check "없는 데이터베이스" 2 '' 'S006 '

run --create "$dir/db"
check "생성" 0 "데이터베이스 생성: $dir/db" ''

run --create "$dir/db"
check "이미 있는 데이터베이스" 2 '' 'S006 '

cat > "$dir/ok.krql" <<'EOF'
테이블 [학생]을 생성 ([학번] 정수 기본키, [이름] 문자열(20));
[학생]에 (1, '김하늘')을 삽입;
EOF
run "$dir/db" < "$dir/ok.krql"
check "파일 입력" 0 '테이블 [학생] 생성
1행 삽입' ''

echo '[학생]에서 모든 행을 조회;' > "$dir/select.krql"
run --buffer-pages 8 "$dir/db" < "$dir/select.krql"
check "다시 열어 조회" 0 '학번 | 이름
1 | 김하늘
(1행)' ''

run "$dir/db" < "$dir/ok.krql"
check "문장 오류" 1 '' 'E004 1번째 문장: '

(cd "$dir" && "$bin" --create && "$bin" < select.krql) > "$dir/out" 2> "$dir/err"; code=$?
check "기본 폴더는 data" 1 '데이터베이스 생성: data' 'E001 1번째 문장: '

for arguments in '--buffer-pages' '--buffer-pages 7' '--buffer-pages 8x' '--buffer-pages -8' \
                 '--wal-limit' '--wal-limit 0' '--wal-limit 1x' '--wal-limit 99999999999' \
                 '--slow-ms' '--slow-ms -1' '--slow-ms x' \
                 '--unknown' 'a b' '--create a b' '--create --buffer-pages 8'; do
    # shellcheck disable=SC2086
    run $arguments < /dev/null
    check "잘못된 사용법: $arguments" 2 '' '사용법: '
done

run --wal-limit 1 --buffer-pages 8 "$dir/db" < "$dir/select.krql"
check "옵션 순서" 0 '학번 | 이름
1 | 김하늘
(1행)' ''

echo "시작; [학생]에 (2, '이바다')를 삽입;" > "$dir/open.krql"
run "$dir/db" < "$dir/open.krql"
check "확정하지 않고 끝냄" 0 '트랜잭션 시작
1행 삽입' '확정하지 않은 트랜잭션을 취소했습니다'

run_wal() { "$wal_bin" "$@" > "$dir/out" 2> "$dir/err"; code=$?; }

cp -r "$dir/db" "$dir/copy"
lsn=$(($(od -An -tu4 -j16 -N4 "$dir/copy/krql.wal")))
run_wal "$dir/copy"
check "정상 종료 뒤의 빈 WAL" 0 "시작 LSN $lsn
끝 LSN $lsn" ''

printf 'garbage' >> "$dir/copy/krql.wal"
before=$(cksum < "$dir/copy/krql.wal")
run_wal --bytes "$dir/copy"
check "끊긴 WAL" 1 "시작 LSN $lsn
LSN ${lsn}에서 끊김: 7바이트가 남아 있음" ''
[ "$before" = "$(cksum < "$dir/copy/krql.wal")" ] || { echo "실패: krql-wal이 WAL을 고침"; failed=1; }

run "$dir/copy" < "$dir/select.krql"
check "끊긴 WAL로 열기" 0 '학번 | 이름
1 | 김하늘
(1행)' '복구: 레코드 0개 중 0개를 다시 실행하고 0개를 되돌렸습니다 ('
grep -q "^복구: LSN ${lsn}에서 WAL이 끊겨 뒤의 7바이트를 버렸습니다$" "$dir/err" ||
    { echo "실패: 끊김 알림이 없음"; failed=1; }

rm "$dir/copy/krql.wal"
run "$dir/copy" < "$dir/select.krql"
check "WAL이 없음" 2 '' 'S011 '
run_wal "$dir/copy"
check "krql-wal: WAL이 없음" 2 '' 'S011 '
run_wal --unknown
check "krql-wal: 잘못된 사용법" 2 '' '사용법: '

# 로그의 시각과 측정한 값을 뺀 내용
log() { sed -E 's/^[^ ]+ //; s/[0-9.]+ms/Nms/g; s/[0-9.]+MB,/NMB,/g; s/[0-9]+페이지/N페이지/g' "$1"; }
expect_log() {
    if [ "$(log "$2")" != "$3" ]; then
        echo "실패: $1"; cat "$2"
        failed=1
    fi
}
opened='정보 열기: N페이지, 버퍼 풀 N페이지, WAL 한도 16.0MB'

[ ! -e "$dir/none" ] || { echo "실패: 없는 데이터베이스에 폴더가 생김"; failed=1; }
mkdir "$dir/empty"
run "$dir/empty" < /dev/null
check "빈 폴더" 2 '' 'S006 '
[ -z "$(ls -A "$dir/empty")" ] || { echo "실패: 빈 폴더에 파일이 생김"; failed=1; }

"$bin" --create "$dir/log" > /dev/null
[ ! -e "$dir/log/krql.log" ] || { echo "실패: 생성할 때 로그가 생김"; failed=1; }
echo '테이블 [표]를 생성 ([번호] 정수);' > "$dir/table.krql"
run --slow-ms 0 --wal-limit 16 "$dir/log" < "$dir/table.krql"
check "로그를 남기며 실행" 0 '테이블 [표] 생성' ''
expect_log "정상 종료의 로그" "$dir/log/krql.log" "$opened
$(log "$dir/log/krql.log" | sed -n 2p)
정보 체크포인트(종료): N페이지, WAL NMB, Nms
정보 정상 종료"
log "$dir/log/krql.log" | sed -n 2p | grep -q '^경고 느린 문장: .*: 테이블 \[표\]를 생성 (\[번호\] 정수);$' ||
    { echo "실패: 느린 문장이 없음"; failed=1; }

cp -r "$dir/log" "$dir/broken"
rm "$dir/broken/krql.log"
printf 'x' | dd of="$dir/broken/krql.db" bs=1 seek=8292 conv=notrunc 2> /dev/null
run "$dir/broken" < "$dir/table.krql"
check "깨진 카탈로그" 2 '' 'S003 '
expect_log "저장소 오류의 로그" "$dir/broken/krql.log" "$opened
오류 $(cat "$dir/err")
오류 비정상 종료"

rm "$dir/log/krql.log"
mkdir "$dir/log/krql.log"
echo '[표]에서 모든 행을 조회;' > "$dir/rows.krql"
run "$dir/log" < "$dir/rows.krql"
check "로그를 쓸 수 없어도 실행" 0 '번호
(0행)' 'krql: 로그를 쓰지 못했습니다'

OneDrive="$dir" run "$dir/db" < "$dir/select.krql"
check "OneDrive 안의 데이터" 0 '학번 | 이름
1 | 김하늘
(1행)' '경고: 데이터 폴더가 OneDrive 안에 있습니다'
grep -q ' 경고 데이터 폴더가 OneDrive 안에' "$dir/db/krql.log" ||
    { echo "실패: OneDrive 경고가 로그에 없음"; failed=1; }

# krql-check. 어떤 경우에도 폴더의 내용이 바뀌지 않는다.
run_check() {
    before=$(cd "$dir/$1" && ls -A && cat ./* 2> /dev/null | cksum)
    "$check_bin" "$dir/$1" > "$dir/out" 2> "$dir/err"; code=$?
    [ "$before" = "$(cd "$dir/$1" && ls -A && cat ./* 2> /dev/null | cksum)" ] ||
        { echo "실패: krql-check가 폴더를 바꿈: $1"; failed=1; }
    sed -E 's/[0-9.]+ms/Nms/; s/[0-9]+페이지/N페이지/; s/ \(저장된 값.*//' "$dir/out" > "$dir/out2"
    mv "$dir/out2" "$dir/out"
}
run_check db
check "krql-check: 정상" 0 '점검: N페이지, 테이블 1개, 인덱스 1개, 행 1개 (Nms)
문제 없음' ''
rm "$dir/broken/krql.log"
run_check broken
check "krql-check: 깨진 카탈로그" 1 '점검: N페이지, 테이블 0개, 인덱스 0개, 행 0개 (Nms)
페이지 1: 체크섬이 맞지 않습니다
페이지의 소속은 검사하지 못했습니다
문제 1개' ''
rm "$dir/broken/krql.wal"
run_check broken
check "krql-check: WAL이 없음" 1 'WAL을 반영하지 않은 결과입니다
점검: N페이지, 테이블 0개, 인덱스 0개, 행 0개 (Nms)
WAL: krql.wal이 없습니다
페이지 1: 체크섬이 맞지 않습니다
페이지의 소속은 검사하지 못했습니다
문제 2개' ''
run_check empty
check "krql-check: 빈 폴더" 2 '' 'S006 '
echo '글' > "$dir/empty/krql.db"
run_check empty
check "krql-check: 다른 파일" 2 '' 'S001 '
for arguments in '--unknown' 'a b'; do
    # shellcheck disable=SC2086
    "$check_bin" $arguments > "$dir/out" 2> "$dir/err"; code=$?
    check "krql-check: 잘못된 사용법: $arguments" 2 '' '사용법: '
done
# 입력이 끝나지 않는 동안 krql은 데이터베이스를 열고 있다.
while [ ! -e "$dir/stop" ]; do sleep 0.05; done | "$bin" "$dir/db" > /dev/null 2>&1 &
krql_pid=$!
tries=0
until "$check_bin" "$dir/db" > "$dir/out" 2> "$dir/err"; code=$?; [ $code = 2 ] || [ $tries = 100 ]; do
    tries=$((tries + 1)); sleep 0.05
done
check "krql-check: 쓰는 중" 2 '' 'S009 '
run "$dir/db" < "$dir/select.krql"
check "두 번째 krql" 2 '' 'S009 '
: > "$dir/stop"
wait $krql_pid

echo '점검; [학생]에서 모든 행을 조회;' > "$dir/check.krql"
run "$dir/db" < "$dir/check.krql"
[ $code = 0 ] && grep -q '^문제 없음$' "$dir/out" || { echo "실패: 점검 문장"; failed=1; }

# 백업은 실행한 위치의 backup 아래에 만들고, 그대로 열 수 있다.
mkdir "$dir/work"
echo "'하나'로 백업; '하나'로 백업;" > "$dir/backup.krql"
(cd "$dir/work" && "$bin" "$dir/db" < "$dir/backup.krql") > "$dir/out" 2> "$dir/err"; code=$?
sed -i -E 's/\(.*\)/(N)/' "$dir/out"
check "백업" 1 '백업 완료: backup/하나 (N)' 'E019 2번째 문장: '
[ "$(ls -A "$dir/work/backup")" = '.lock
하나' ] && [ "$(ls -A "$dir/work/backup/하나" | tr '\n' ' ')" = 'krql.db krql.wal ' ] ||
    { echo "실패: 백업 폴더의 내용"; failed=1; }
cp -r "$dir/work/backup/하나" "$dir/restored"
run_check restored
check "백업본의 krql-check" 0 '점검: N페이지, 테이블 1개, 인덱스 1개, 행 1개 (Nms)
문제 없음' ''
run "$dir/restored" < "$dir/select.krql"
check "복원한 백업" 0 '학번 | 이름
1 | 김하늘
(1행)' ''
cp "$dir/db/krql.wal" "$dir/restored/krql.wal"
run "$dir/restored" < "$dir/select.krql"
check "원본의 WAL과 섞음" 2 '' 'S011 '

# 읽기 전용으로 연 파일에는 출력할 수 없다.
"$bin" "$dir/db" < "$dir/select.krql" 2> "$dir/err" 1< "$dir/select.krql"; code=$?
: > "$dir/out"
check "출력 실패" 2 '' 'krql: 결과를 출력하지 못했습니다'

# 터미널에서는 프롬프트를 보여 주고 오류 뒤에도 계속한다.
if command -v script > /dev/null; then
    printf '[없음]에서 모든 행을 조회;\n[학생]에서\n[이름]을 조회;\n\004' |
        script -qec "'$bin' '$dir/db'" /dev/null > "$dir/tty" 2>&1; code=$?
    if [ $code != 0 ] || ! grep -q 'krql> ' "$dir/tty" || ! grep -q 'E001 1번째 문장' "$dir/tty" ||
       ! grep -q '^(1행)' "$dir/tty"; then
        echo "실패: 터미널 입력 (종료 코드 $code)"; cat "$dir/tty"
        failed=1
    fi

    # 데이터베이스가 없으면 만들지 묻는다.
    tty() { printf "$1" | script -qec "'$bin' '$dir/$2'" /dev/null > "$dir/tty" 2>&1; code=$?; }
    tty '아니오\n' first
    [ $code = 2 ] && grep -q '만들까요? (예/아니오)' "$dir/tty" && grep -q 'S006 ' "$dir/tty" &&
        [ ! -e "$dir/first" ] || { echo "실패: 만들지 않음"; cat "$dir/tty"; failed=1; }
    tty '예\n테이블 [표]를 생성 ([번호] 정수);\n\004' first
    [ $code = 0 ] && grep -q '데이터베이스 생성: ' "$dir/tty" && grep -q '> 테이블 \[표\] 생성' "$dir/tty" ||
        { echo "실패: 만들고 열기"; cat "$dir/tty"; failed=1; }
    rm "$dir/first/krql.db"
    tty '예\n' first
    [ $code = 2 ] && ! grep -q '만들까요' "$dir/tty" && [ ! -e "$dir/first/krql.db" ] ||
        { echo "실패: 데이터 파일만 없을 때 물음"; cat "$dir/tty"; failed=1; }
fi

exit $failed
