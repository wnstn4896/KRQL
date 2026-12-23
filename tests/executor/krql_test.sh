#!/bin/sh
# krql의 인자, 출력, 종료 코드를 확인한다. 사용법: krql_test.sh <krql>
set -u
bin=$1
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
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
                 '--unknown' 'a b' '--create a b' '--create --buffer-pages 8'; do
    # shellcheck disable=SC2086
    run $arguments < /dev/null
    check "잘못된 사용법: $arguments" 2 '' '사용법: '
done

if [ -w /dev/full ]; then
    "$bin" "$dir/db" < "$dir/select.krql" > /dev/full 2> "$dir/err"; code=$?
    : > "$dir/out"
    check "출력 실패" 2 '' 'krql: 결과를 출력하지 못했습니다'
fi

# 터미널에서는 프롬프트를 보여 주고 오류 뒤에도 계속한다.
if command -v script > /dev/null; then
    printf '[없음]에서 모든 행을 조회;\n[학생]에서\n[이름]을 조회;\n\004' |
        script -qec "'$bin' '$dir/db'" /dev/null > "$dir/tty" 2>&1; code=$?
    if [ $code != 0 ] || ! grep -q 'krql> ' "$dir/tty" || ! grep -q 'E001 1번째 문장' "$dir/tty" ||
       ! grep -q '^(1행)' "$dir/tty"; then
        echo "실패: 터미널 입력 (종료 코드 $code)"; cat "$dir/tty"
        failed=1
    fi
fi

exit $failed
