# 2026_SystemSW
# RV32IM Two-Pass 어셈블러 구현 및 CPUlator 검증 보고서

## 1. 프로젝트 개요 및 개발 목표

본 프로젝트는 제한된 문법의 RISC-V 어셈블리 소스 파일(`.s`)을 입력받아 CPUlator의 **RV32-DE10-Lite** 시뮬레이터 환경에서 직접 적재 및 실행할 수 있는 Raw Binary 파일(`prog.bin`)과 어셈블리 리스팅 파일(`prog.lst`)을 생성하는 C언어 기반 Two-pass 어셈블러(`rv32im_as.c`)를 구현하는 것을 목표로 하였다.

### 1.1 핵심 실행 환경 및 메모리 배치 사양

초기 과제 명세에 따라 어셈블러의 타깃 아키텍처와 바이너리 레이아웃을 다음과 같이 설정하였다.

| 구분 | 세부 사양 및 규칙 |
| :--- | :--- |
| **대상 명령어 집합** | RV32IM (기본 정수 연산 + M 곱셈/나눗셈 확장) + CSR 및 Machine-mode 시스템 명령어 |
| **실행 시뮬레이터** | CPUlator RV32-DE10-Lite (`rv32-de10-lite`) |
| **로드 주소 및 시작 PC** | `0x00010000` (ELF 헤더가 없는 순수 Raw Binary 형식) |
| **엔디언(Endianness)** | 리틀엔디안 (Little-Endian) |
| **영역 배치 및 정렬** | `.text` 배치 후 16바이트 경계 정렬 $\rightarrow$ `.data` 배치 후 16바이트 경계 정렬 (`.bss`는 `.bin` 미포함) |
| **사전 정의 심볼** | `TEXT_START = 0x00010000`, `_data_start`, `_bss_start`, `_bss_end`, `_stack_top = 0x00040000` |
| **출력 산출물** | `prog.bin` (필수 실행 바이너리), `prog.lst` (주소·기계어·확장 명령어·심볼 테이블 기록) |

---

## 2. 아키텍처 및 동작 원리

외부 라이브러리 없이 C 표준 라이브러리(`stdio.h`, `stdlib.h`, `string.h`, `ctype.h`, `stdint.h`, `stdbool.h`)만을 사용하여 단일 소스 파일(`rv32im_as.c`)로 전체 파이프라인을 구성하였다. 전방 참조(Forward Reference) 라벨의 주소를 정확히 계산하기 위해 **Two-pass(2회 순회) 구조**로 설계하였다.

### 2.1 핵심 자료구조

1. **소스 라인 버퍼 (`SourceLine`)**: 입력 파일의 원본 문자열(`raw`)과 줄 번호(`line_no`)를 메모리에 적재하여 Pass 1과 Pass 2가 동일한 라인 번호 기준으로 파싱 및 오류 보고를 수행하도록 하였다.
2. **심볼 테이블 (`Symbol`)**: 라벨, `.equ` 상수, 사전 정의 심볼의 이름(`name`), 64비트 부호 있는 값(`value`), 소속 영역(`SEC_TEXT`, `SEC_DATA`, `SEC_BSS`, `SEC_ABS`), 정의 완료 여부(`defined`), 전역 심볼 여부(`is_global`), `.equ` 상수 여부(`is_equ`)를 저장하였다.
3. **섹션 관리 버퍼 (`SectionBuf`)**: `.text`, `.data`, `.bss` 각각의 독립적인 위치 카운터(`offset`)와 출력 바이트 동적 배열(`buf`, `size`, `cap`)을 관리하여 소스 코드 중간에 영역 지시어가 반복 등장하더라도 기존 오프셋에 이어서 배치되도록 하였다.

### 2.2 Two-Pass 처리 흐름

* **Pass 1 (파싱, 크기 계산 및 주소 확정)**
  * 소스 파일을 줄 단위로 읽어 `#` 이후 주석을 제거하고 선행 라벨(`label:`), 지시어(`.text`, `.data`, `.bss`, `.equ`, `.align`, `.space`, `.byte`, `.half`, `.word`, `.ascii`, `.asciz`, `.globl`/`.global`), 명령어 및 피연산자를 분리하였다.
  * 각 명령어가 차지하는 실제 바이트 크기를 계산하였다. 기본 명령어는 4바이트, `la`는 항상 8바이트(`auipc` + `addi`), `li`는 즉시값이 12비트 부호 있는 범위(`-2048 ~ 2047`)이면 4바이트(`addi`), 그 외에는 8바이트(`lui` + `addi`)로 산정하였다.
  * Pass 1 종료 직후 `finalize_layout_symbols()`를 호출하여 `.text` 끝을 16바이트 정렬한 `_data_start`, `.data` 끝을 16바이트 정렬한 `_bss_start`, `.bss` 끝 주소인 `_bss_end`를 최종 확정하였다.
* **Pass 2 (기계어 인코딩 및 파일 생성)**
  * 확정된 심볼 테이블을 바탕으로 분기(`B-type`) 및 점프(`J-type`, `la`)의 PC 상대 오프셋(`target_address - current_PC`)을 계산하고 짝수 정렬 및 범위 초과를 검증하였다.
  * 20여 종의 가상 명령어를 기본 명령어 시퀀스로 확장한 뒤 32비트 리틀엔디안 기계어로 변환하여 섹션 버퍼에 기록하였다.
  * Pass 1 또는 Pass 2에서 오류가 1건이라도 검출되면 불완전한 바이너리가 남지 않도록 `prog.bin` 생성을 차단하였다.

### 2.3 명령어 인코딩 및 상·하위 즉시값 분할 원리

RISC-V 명령어 형식(R/I/S/B/U/J)별 비트 필드를 정확히 조립하기 위해 전용 비트 마스크 함수를 작성하였다. 특히 `li`와 `la`에서 32비트 상수 또는 PC 상대 델타(`delta`)를 상위 20비트와 하위 12비트로 분리할 때, 하위 12비트(`addi`)가 부호 확장(Sign-Extension)되면서 상위 비트에 `-1`이 더해지는 효과를 보정하기 위해 `0x800`을 더하는 반올림 규칙을 적용하였다.

~~~c
/* 상위 20비트(hi)와 하위 12비트(lo) 분리 규칙: lo는 -2048 ~ 2047 범위 유지 */
static bool split_hi_lo_20(int64_t val, int line_no, const char *ctx,
                            uint32_t *out_uimm20, int32_t *out_lo12) {
    if (val < -(1ll << 31) || val > 0xFFFFFFFFll) {
        char buf[160];
        snprintf(buf, sizeof(buf), "%s 값이 32비트 범위를 벗어났습니다 (%lld)", ctx, (long long)val);
        asm_error(line_no, buf);
        return false;
    }
    int64_t s32 = (int64_t)(int32_t)(uint32_t)(uint64_t)val;
    int64_t hi = (s32 + 0x800ll) >> 12;
    int64_t lo = s32 - (hi * 4096ll);

    if (lo < -2048ll || lo > 2047ll) {
        char buf[160];
        snprintf(buf, sizeof(buf), "%s 하위 즉시값 범위 초과 (lo=%lld)", ctx, (long long)lo);
        asm_error(line_no, buf);
        return false;
    }
    *out_uimm20 = (uint32_t)(((uint64_t)hi << 12) & 0xFFFFF000ull);
    *out_lo12 = (int32_t)lo;
    return true;
}
~~~

---

## 3. 단계별 트러블슈팅 및 개선 과정 (과정 문서)

초기 구현 코드를 Visual Studio(MSVC)에서 컴파일하고 실제 DE10-Lite 주변장치 제어 예제(`asm_example1.s`, `asm_example3.s`, `asm_example4.s`)를 어셈블·검증하는 과정에서 여러 컴파일 경고와 파싱 한계가 드러났으며, 이를 단계별로 진단하고 수정하였다.

| 단계 | 발생 현상 / 오류 메시지 | 근본 원인 분석 | 해결 조치 |
| :--- | :--- | :--- | :--- |
| **1단계: MSVC 빌드 환경 설정** | `warning C4819` (코드 페이지 949 경고) 및 `error C4996` (`fopen` 보안 오류) 발생 | 소스 내 UTF-8 특수문자(`±`, `·`)를 MSVC가 기본 CP949로 해석하였고, 표준 `fopen` 호출에 대해 CRT 보안 경고가 활성화되어 있었음 | 프로젝트 속성에서 전처리기 정의 `_CRT_SECURE_NO_WARNINGS`와 컴파일러 추가 옵션 `/utf-8`을 지정하여 해결함 |
| **2단계: PowerShell 한글 깨짐 및 경로 혼동** | PowerShell 오류 메시지가 `?ㅻ쪟` 형태로 깨지고, CPUlator 파일 열기 창에서 `prog.bin`이 보이지 않음 | PowerShell 기본 출력 인코딩이 CP949로 설정되어 UTF-8 출력을 잘못 디코딩하였고, 파일 탐색기가 `다운로드\assembler_task`를 열고 있었음 | `[Console]::OutputEncoding = [System.Text.Encoding]::UTF8`로 콘솔 인코딩을 전환하고 작업 경로를 `D:\assembler_task`로 일치시킴 |
| **3단계: 32비트 MMIO 주소 `li` 범위 초과** | `asm_example1.s`에서 `li t0, 0xFF200000` 처리 시 `상위 20비트 범위 초과 (hi=1044992)` 오류 발생 | `0xFF200000`을 64비트 양수(`4280287232`)로만 계산하여 `hi`가 20비트 부호 있는 한계(`524287`)를 초과함 | 32비트 범위(`-2^31 ~ 0xFFFFFFFF`) 입력값을 `(int32_t)(uint32_t)`로 부호 정규화한 뒤 `hi`와 `lo`를 분리하도록 수정함 |
| **4단계: 상수 비트·산술 수식 미지원** | `(1 << IRQ_TIMER) \| (1 << IRQ_KEY)`, `0x80000000 \| IRQ_TIMER`, `SCREEN_H * 512 / 4` 구문 오류 | 초기 `eval_value()`가 단일 리터럴이나 단일 심볼만 허용하여 복합 상수 수식을 평가하지 못함 | 괄호, 단항(`+`, `-`, `~`), 곱셈/나눗셈(`*`, `/`), 덧셈/뺄셈(`+`, `-`), 시프트(`<<`, `>>`), 비트 연산(`&`, `^`, `\|`) 및 심볼 치환을 지원하는 재귀 하향 수식 평가기를 구현함 |
| **5단계: 추가 가상 명령어 및 문자열 이스케이프** | `csrs`, `bgtz`, `bltz` 미인식 오류 및 `STR_BS: .asciz "\b \b"`의 `\b` 이스케이프 오류 발생 | 표준 가상 명령어 목록 외에 실전 예제에서 쓰이는 축약 분기·CSR 니모닉과 백스페이스(`\b`)·16진수(`\xHH`) 이스케이프가 누락되어 있었음 | `csrs` $\rightarrow$ `csrrs`, `bgtz` $\rightarrow$ `blt x0, rs, L`, `bltz` $\rightarrow$ `blt rs, x0, L` 변환 규칙과 `\b`, `\xHH` 디코딩을 추가함 |
| **6단계: CPUlator 바이너리 로드 형식 오류** | `Invalid number format at byte position 1 while trying to parse "\x01"` 오류 발생 | CPUlator의 **Load/Save Memory** 패널에서 File format이 기본값인 `Text, CRLF`로 되어 있어 Raw Binary를 텍스트 숫자로 파싱하려 함 | File format을 **Binary**로 변경하고 Start address를 `10000`(`0x00010000`)으로 지정하여 정상 적재에 성공함 |

### 3.1 재귀 하향 상수 수식 평가기 구현 코드 발췌

예제 파일 수정 없이 심볼과 비트 연산자·괄호가 결합된 즉시값을 계산하기 위해 `rv32im_as.c`에 도입한 수식 파서의 핵심 구조는 다음과 같다.

~~~c
/* 연산자 우선순위: ()/리터럴/심볼 -> 단항(+/-/~) -> *,/ -> +,- -> <<,>> -> & -> ^ -> | */
static int64_t expr_parse_bitwise_or(ExprCtx *c) {
    int64_t v = expr_parse_bitwise_xor(c);
    while (c->ok) {
        expr_skip_ws(c);
        if (*c->p == '|') {
            c->p++;
            v |= expr_parse_bitwise_xor(c);
        } else {
            break;
        }
    }
    return v;
}
~~~

---

## 4. 검증 결과 및 실행 확인 (결과 문서)

수정을 완료한 어셈블러로 각 예제 소스를 어셈블한 뒤, 생성된 `prog.bin`을 CPUlator(`https://cpulator.01xz.net/?sys=rv32-de10-lite`)의 `0x00010000` 번지에 Binary 모드로 로드하고 `pc = 0x00010000`에서 실행하여 동작을 검증하였다.

### 4.1 예제별 빌드 및 시뮬레이터 동작 검증 요약

| 테스트 예제 | 빌드 결과 및 생성 크기 | 주요 검증 명령어 및 기능 | CPUlator 실행 검증 결과 |
| :--- | :--- | :--- | :--- |
| **`asm_example1.s`** (스톱워치) | 빌드 성공 (`.text=720B`, `.data=32B`) | `csrw mtvec`, `csrs mie`, `csrsi mstatus`, `mret`, `divu`, `remu`, 타이머 IRQ 16 및 KEY IRQ 18 인터럽트 처리 | `Step Into`/`Step Over`로 트랩 핸들러 등록 확인 후 `Continue` 실행 시 `KEY0` 입력에 따라 `LEDR0` 점등 및 `HEX5-0`의 분·초·1/100초 카운트 증가, `KEY1` 입력 시 `00 00 00` 리셋 동작을 확인함 |
| **`asm_example3.s`** (VGA 공 튀기기) | 빌드 성공 (`prog.bin`, `prog.lst` 정상 생성) | `mul`, `remu`, `divu`, `bgtz`, `sh`, `lhu`, VGA 픽셀 버퍼(`0xFF203020`, `0x03F00000`) 및 문자 버퍼(`0x09000000`) 제어 | 더블 버퍼링과 수직 동기(`WAIT_VSYNC`) 대기를 통해 VGA 화면에서 8×8 사각형 공이 벽에 반사되며 이동하고, `SW2-0` 변경 시 속도 변화 및 `KEY0`/`KEY1` 입력 시 색상 순환과 바운스 카운트 리셋이 정상 동작함 |
| **`asm_example4.s`** (JTAG UART 명령 해석기) | 빌드 성공 (`prog.bin`, `prog.lst` 정상 생성) | `bltz`, `bgtu`, `bltu`, `ori`, `.asciz "\b \b"`, JTAG UART(`0xFF201000`) 폴링 송수신 및 타이머 인터럽트 | JTAG UART 터미널에서 백스페이스 편집과 에코가 정상 작동하며, `HELP`, `LED 0x155`, `HEX 1234`, `SW`, `TIMER <ms>` 명령 입력 시 보드의 `LEDR`, `HEX5-0`, `SW` 상태 출력 및 주기적 `LEDR9` 토글이 정확히 수행됨 |

### 4.2 리스팅 파일(`prog.lst`) 및 메모리 역어셈블리 대조

`prog.lst`에 기록된 `0x00010000`부터의 명령어 주소, 32비트 리틀엔디안 기계어 워드, 가상 명령어 확장 결과(`la` $\rightarrow$ `auipc` + `addi`, `li` $\rightarrow$ `lui` + `addi`), 그리고 하단 심볼 테이블의 `.text`(`T`), `.data`(`D`), `.bss`(`B`), `.equ` 상수(`A`) 및 전역 심볼(`G`) 표시가 CPUlator의 Memory 및 Disassembly 뷰와 1:1로 일치함을 확인하였다.

---

## 5. 빌드 및 실행 가이드

### 5.1 컴파일 방법

* **Visual Studio (Windows)**
  1. 빈 프로젝트 생성 후 `rv32im_as.c`를 소스 파일로 추가한다.
  2. **프로젝트 속성 $\rightarrow$ C/C++ $\rightarrow$ 전처리기 정의**에 `_CRT_SECURE_NO_WARNINGS`를 추가하고, **C/C++ $\rightarrow$ 명령줄 $\rightarrow$ 추가 옵션**에 `/utf-8`을 입력한다.
  3. `Ctrl + Shift + B`로 빌드하여 `rv32im_as.exe`를 생성한다.
* **GCC (Linux / MinGW)**
  ~~~bash
  gcc -std=c11 -Wall -Wextra -O2 rv32im_as.c -o rv32im_as
  ~~~

### 5.2 어셈블 및 CPUlator 실행 절차

1. 작업 폴더에서 어셈블러를 실행하여 `prog.bin`과 `prog.lst`를 생성한다.
   ~~~powershell
   [Console]::OutputEncoding = [System.Text.Encoding]::UTF8
   .\rv32im_as.exe asm_example1.s
   ~~~
2. 웹 브라우저에서 CPUlator RV32-DE10-Lite(`https://cpulator.01xz.net/?sys=rv32-de10-lite`)에 접속한다.
3. 우측 **Load/Save Memory** 패널에서 **File format $\rightarrow$ Format**을 **`Binary`**로 설정하고, **Start address**에 **`10000`**(`0x00010000`)을 입력한 뒤 **Load from file ...** 버튼으로 `prog.bin`을 불러온다.
4. 좌측 **Registers** 패널에서 **`pc`** 레지스터 값이 `0x00010000`인지 확인(필요 시 수정)한 뒤 상단 **Continue** 또는 **Step Into / Step Over** 버튼으로 시뮬레이션을 실행한다.
