#!/bin/sh
# krql-parse의 출력, 오류 출력, 종료 코드를 확인한다. 사용법: krql_parse_test.sh <krql-parse>
set -u
bin=$1
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
failed=0

# check 이름 기대종료코드 기대stdout 기대stderr (실제 결과는 $code, $dir/out, $dir/err)
check() {
    if [ "$code" != "$2" ] || [ "$(cat "$dir/out")" != "$3" ] || [ "$(cat "$dir/err")" != "$4" ]; then
        echo "실패: $1 (종료 코드 $code, 기대 $2)"
        echo "stdout: $(cat "$dir/out")"
        echo "stderr: $(cat "$dir/err")"
        failed=1
    fi
}

printf '시작;\n확정;\n' > "$dir/ok.krql"

"$bin" < "$dir/ok.krql" > "$dir/out" 2> "$dir/err"; code=$?
check "표준 입력" 0 '{"kind":"begin"}
{"kind":"commit"}' ''

"$bin" "$dir/ok.krql" > "$dir/out" 2> "$dir/err"; code=$?
check "파일" 0 '{"kind":"begin"}
{"kind":"commit"}' ''

printf '' | "$bin" > "$dir/out" 2> "$dir/err"; code=$?
check "빈 입력" 0 '' ''

printf '시작;\n상태;\n확정;' | "$bin" > "$dir/out" 2> "$dir/err"; code=$?
check "앞 문장은 출력하고 첫 오류에서 멈춤" 1 '{"kind":"begin"}' \
    "K101 2:3: '조회' 자리에 ';'이(가) 왔습니다"

"$bin" "$dir/none" > "$dir/out" 2> "$dir/err"; code=$?
check "없는 파일" 2 '' "krql-parse: 입력을 읽지 못했습니다: $dir/none"

"$bin" "$dir" > "$dir/out" 2> "$dir/err"; code=$?
check "디렉터리" 2 '' "krql-parse: 입력을 읽지 못했습니다: $dir"

"$bin" a b > "$dir/out" 2> "$dir/err"; code=$?
check "인자가 너무 많음" 2 '' '사용법: krql-parse [파일]
파일을 생략하면 표준 입력을 읽습니다.'

if [ -w /dev/full ]; then
    "$bin" "$dir/ok.krql" > /dev/full 2> "$dir/err"; code=$?
    : > "$dir/out"
    check "출력 실패" 2 '' 'krql-parse: 결과를 출력하지 못했습니다'
fi

exit $failed
