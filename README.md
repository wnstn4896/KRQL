# KRQL (Korean Query Language)

자체 개발한 한글 질의 언어 **KRQL**과, 이 언어로 동작하는 학습용 단일 노드 DBMS입니다. C++20으로 작성되었습니다.

```
테이블 [학생]을 생성 ([학번] 정수 기본키, [이름] 문자열(20), [학과] 문자열(30));
[학생]에 (20230001, '김하늘', '컴퓨터공학')을 삽입;
[학생]에서 [학과] = '컴퓨터공학'인 [이름], [학번]을 조회;
```

> **엔진 v1.0의 기능을 모두 구현했고, 이제 직접 운용하며 시험하는 단계입니다.** 저장 형식은 앞으로 바뀔 수 있습니다. 학습용이므로 실제 데이터를 보관하는 데 쓰지 마세요.

## 목적

실제 배포 목적으로 기능하는 DBMS를 만드는 것이 아니라, 자체적으로 시스템 환경을 구축하여 DBMS 내부 원리를 이해하고 직접 운용해 보는 것이 목적입니다. 엔진을 만든 뒤 일부러 장애를 일으켜 진단하고, 성능을 측정하고, 저장 형식을 바꾸고, 백업에서 복구해 봅니다. 그래서 기능과 관찰 가능성이 충돌하면 관찰 가능성을 택합니다.

## KRQL 문법

이름은 `[ ]`로, 문자열은 `' '`로 감쌉니다. 모든 문장은 명사형으로 끝나고 `;`로 닫습니다.

| 하는 일 | 예시 |
|---|---|
| 조건 조회 | `[학생]에서 [학과] = '통계학' 그리고 [학번] >= 20230000인 [이름]을 조회;` |
| 전체 조회 | `[학생]에서 모든 행을 조회;` |
| 수정 | `[학생]에서 [학번] = 20230001인 행의 [학과]를 '통계학'으로 수정;` |
| 삭제 | `[학생]에서 [학번] = 20230001인 행을 삭제;` |
| 인덱스 생성 | `[학생]의 [학과]에 인덱스 [학과_색인]을 생성;` |
| 트랜잭션 | `시작;` `확정;` `취소;` |
| 실행계획 | `실행계획 [학생]에서 [학번] = 20230001인 [이름]을 조회;` |
| 운용 | `상태 조회;` `점검;` `'backup_01'로 백업;` |

- 조건 없이 모든 행을 다루려면 `모든 행`이라고 써야 합니다. 실수로 전체를 수정하거나 삭제하는 일을 막기 위해서입니다.
- 조사가 받침과 맞지 않아도(`[학생]를`) 오류로 처리하지 않습니다.

더 많은 문장과 오류 예시는 [parser_examples.txt](tests/data/parser_examples.txt)에 있습니다.

## 빌드와 실행

Linux(WSL2 포함)와 Windows에서 빌드합니다. Ubuntu 24.04 기준으로 필요한 도구는 다음과 같습니다.

```bash
sudo apt-get install -y build-essential cmake ninja-build git
```

```bash
git clone https://github.com/wnstn4896/KRQL.git
cd KRQL
cmake --preset release
cmake --build --preset release
```

Windows에서는 MinGW-w64 GCC(UCRT), CMake, Ninja가 필요하고 프리셋 이름 앞에 `windows-`를 붙입니다. Windows 10 1903 이상의 64비트와 로컬 NTFS 디스크를 지원합니다.

```bash
cmake --preset windows-release
cmake --build --preset windows-release
```

실행 파일은 `build/windows-release/krql.exe`에 생깁니다. 데이터 폴더의 형식은 두 운영체제에서 같습니다. 단, 같은 폴더를 Windows와 WSL에서 동시에 열면 안 됩니다.

데이터베이스를 만들고 엽니다. 폴더를 생략하면 `data`를 씁니다. 터미널에서 바로 열면 데이터베이스가 없을 때 만들지 물어봅니다.

```bash
build/release/krql --create
build/release/krql
```

문장은 `;`를 입력하면 실행됩니다. `Ctrl+D`로 끝냅니다. Windows에서는 `Ctrl+Z`를 누르고 Enter를 누릅니다.

```
krql> 테이블 [학생]을 생성 ([학번] 정수 기본키, [이름] 문자열(20));
테이블 [학생] 생성
krql> [학생]에 (20230001, '김하늘')을 삽입;
1행 삽입
krql> [학생]에서 모든 행을 조회;
학번 | 이름
20230001 | 김하늘
(1행)
```

파일에 적은 문장을 실행할 수도 있습니다. 이때는 첫 오류에서 멈춥니다.

```bash
build/release/krql < 문장.krql
```

### Windows 설치 프로그램

[Releases](https://github.com/wnstn4896/KRQL/releases/latest)에서 `KRQL-1.0.0-setup.exe`를 내려받아 실행합니다. Windows 10 1903 이상의 64비트가 필요합니다.

- 관리자 권한 없이 현재 사용자에게만 설치합니다.
- 시작 메뉴의 `KRQL`로 열면 데이터베이스는 `문서\KRQL\data`에, 백업은 `문서\KRQL\backup`에 생깁니다.
- 새 버전은 그대로 덮어 설치합니다. `krql`이 실행 중이면 먼저 끝내야 합니다.
- 제거해도 `문서\KRQL`은 지우지 않습니다.
- 코드 서명이 없어서 Windows가 "알 수 없는 게시자"라고 경고할 수 있습니다. PowerShell의 `Get-FileHash`로 계산한 값이 `SHA256SUMS.txt`와 같은지 확인하세요.

누구나 설치해서 사용할 수 있습니다. 수정과 재배포는 허용하지 않습니다.

설치 프로그램을 직접 만들려면 [Inno Setup 6](https://jrsoftware.org/isinfo.php)을 설치한 뒤 실행합니다. `build/windows-release/installer/`에 설치 프로그램과 해시를 적은 `SHA256SUMS.txt`가 생깁니다.

```bash
cmake --preset windows-release
cmake --build --preset windows-release --target installer
```

설치와 제거의 시험은 시작 메뉴와 사용자 PATH를 잠시 바꾸므로 `ctest`에 넣지 않았습니다. 끝나면 PATH를 되돌리고, KRQL이 이미 설치되어 있거나 `문서\KRQL`이 있으면 시작하지 않습니다.

```powershell
powershell -ExecutionPolicy Bypass -File tests\windows\installer_test.ps1 build\windows-release\installer\KRQL-1.0.0-setup.exe
```

### 트랜잭션과 복구

`시작` 없이 실행한 문장은 하나씩 자동으로 확정합니다. 여러 문장을 묶으려면 `시작`과 `확정`(또는 `취소`)을 씁니다. 트랜잭션 중에는 프롬프트가 `krql*> `로 바뀝니다.

```
krql> 시작;
트랜잭션 시작
krql*> [학생]에 (20230002, '이바다')를 삽입;
1행 삽입
krql*> 취소;
트랜잭션 취소
```

변경 내용은 데이터 파일(`krql.db`)보다 WAL(`krql.wal`)에 먼저 기록합니다. 강제로 종료되면 다음에 열 때 WAL을 읽어, 확정된 변경은 되살리고 확정되지 않은 변경은 되돌립니다. 두 파일은 한 쌍이므로 하나만 지우거나 옮기면 안 됩니다.

WAL이 16MB를 넘으면 내용을 데이터 파일에 모두 쓰고 비웁니다. 한도는 `--wal-limit`(MB), 버퍼 풀의 크기는 `--buffer-pages`(8KB 페이지 수)로 바꿉니다.

```bash
build/release/krql --wal-limit 64 --buffer-pages 1024
```

`krql-wal`은 WAL의 레코드를 한 줄씩 보여 줍니다. `--bytes`를 주면 바뀐 바이트도 보여 줍니다. 정상 종료하면 WAL이 비므로, 데이터베이스가 열려 있거나 강제로 종료된 뒤에 내용을 볼 수 있습니다.

```bash
build/release/krql-wal
```

### 실행계획과 상태

`실행계획`은 조회를 실제로 실행하고, 행 대신 읽은 방법과 양을 보여 줍니다. 아래는 2만 행에서 5천 행을 찾은 예입니다.

```
krql> 실행계획 [학생]에서 [학과] = '수학'인 행을 조회;
방법: 전체 읽기
읽은 행: 20000
결과 행: 5000
페이지 요청: 179 (버퍼 풀 89, 파일 90)
시간: 4.3ms
```

`상태 조회`는 버퍼 풀의 적중률과 바뀐 페이지, 데이터 파일과 WAL의 크기, 체크포인트 수 등을 보여 줍니다. 횟수는 데이터베이스를 연 뒤부터 셉니다.

### 로그

데이터 폴더의 `krql.log`에 열기와 종료, 복구, 체크포인트, 저장소 오류를 한 줄씩 남깁니다. 100ms 이상 걸린 문장은 원문과 함께 남기며, 기준은 `--slow-ms`로 바꿉니다. 0이면 모든 문장을 남깁니다.

```bash
build/release/krql --slow-ms 10
```

**문장에 적은 데이터 값이 로그에 그대로 남습니다.** 로그는 자동으로 나누거나 지우지 않습니다.

### 점검

`점검`은 디스크에 있는 내용이 올바른지 검사합니다. 모든 페이지의 체크섬과 구조, 행과 인덱스의 일치, 어디에도 속하지 않는 페이지를 확인하며, 문제를 찾아도 멈추지 않고 모두 보여 줍니다. 고치지는 않습니다.

```
krql> 점검;
점검: 42페이지, 테이블 1개, 인덱스 1개, 행 5000개 (8.7ms)
문제 없음
```

`krql-check`는 닫혀 있는 데이터베이스를 같은 방법으로 검사합니다. `krql`이 열지 못하는 데이터베이스도 검사할 수 있고, 어떤 파일도 바꾸지 않습니다. WAL에 남은 내용이 있으면 메모리에서만 복구한 뒤 검사합니다. 종료 코드는 문제가 없으면 0, 있으면 1, 검사하지 못했으면 2입니다.

```bash
build/release/krql-check
```

### 백업과 복원

`백업`은 확정된 내용을 `krql`을 실행한 위치의 `backup/이름` 폴더에 복사합니다. 임시 폴더에 복사하고 검사까지 마친 뒤 이름을 바꾸므로, 중간에 끊겨도 만들다 만 백업이 `backup/이름`에 남지 않습니다.

```
krql> 'backup_01'로 백업;
백업 완료: backup/backup_01 (42페이지, 0.3MB, 22.6ms)
```

백업 이름은 두 운영체제에서 모두 폴더 이름으로 쓸 수 있어야 합니다. `backup/.lock`은 여러 `krql`이 동시에 백업하지 못하게 하는 빈 파일입니다.

백업본은 그대로 열 수 있는 데이터 폴더입니다. 복원하려면 `krql`을 끝내고, 원래 폴더를 옮겨 둔 뒤 백업본을 **복사**합니다. 백업본을 직접 열어 고치면 더는 그 시점의 백업이 아닙니다.

```bash
build/release/krql-check backup/backup_01
mv data data.old
cp -r backup/backup_01 data
```

`krql.db`와 `krql.wal`은 항상 함께 옮겨야 합니다. 백업본은 원본과 다른 번호를 가지므로, 원본의 WAL과 섞으면 열리지 않습니다. 백업은 같은 디스크에 만들어지므로, 디스크 고장에 대비하려면 다른 디스크로도 복사하세요.

### 구문 분석 결과 보기

`krql-parse`는 KRQL을 읽어 문장마다 JSON 한 줄을 출력합니다. 파일 경로를 주면 파일을, 없으면 표준 입력을 읽습니다.

```bash
echo "[학생]에서 [학번] = 20230001인 [이름]을 조회;" | build/release/krql-parse
```

```json
{"kind":"select","table":"학생","columns":["이름"],"where":{"op":"=","column":"학번","value":20230001}}
```

문장이 잘못되면 오류 코드와 위치(줄:칸)를 알려 줍니다.

```
K103 1:8: 조건 없이 행을 지정했습니다. 전체를 다루려면 '모든 행'이라고 쓰세요
```

### 테스트

ASan과 UBSan을 켠 상태로 실행합니다. 처음 구성할 때 GoogleTest를 내려받으므로 인터넷 연결이 필요합니다.

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Windows에서는 Git Bash에서 `windows-debug` 프리셋으로 실행합니다. 이 컴파일러에는 ASan이 없어 UBSan만 켭니다. GoogleTest를 내려받다가 인증서 오류(`status_code: 60`)가 나면, Git에 들어 있는 인증서 목록을 알려 줍니다.

```bash
cmake --preset windows-debug -DCMAKE_TLS_CAINFO="C:/Program Files/Git/mingw64/etc/ssl/certs/ca-bundle.crt"
```

## 진행 상황

### 1. 엔진 v1.0

- [x] 파서
- [x] 페이지 저장과 버퍼 풀
- [x] 테이블과 B+Tree
- [x] 실행기와 카탈로그
- [x] WAL과 장애 복구
- [x] 실행계획과 상태 지표
- [x] 로그
- [x] 점검
- [x] 백업

### 2. 운용

- [ ] 장애 실험과 진단 보고서
- [ ] 성능 측정
- [ ] 저장 형식 v1 → v2 이전

### 3. 비교

- [ ] PostgreSQL 또는 MySQL의 튜닝, 백업·복구, 복제, 업그레이드를 운용하고 KRQL DBMS와 비교

v1.0에서는 조인, 집계, 정렬, NULL, MVCC, 동시 접속, 네트워크 서버, 사용자 권한, 복제를 다루지 않습니다.

## 개발 방식

명세와 설계 결정, 검증, 장애 진단은 제가 하고, 구현과 테스트 작성은 AI(Claude)가 명세에 따라 맡습니다.

실행 코드는 C++ 표준 라이브러리와 운영체제 API(POSIX, Win32)만 사용합니다. 테스트에는 GoogleTest를 씁니다.
