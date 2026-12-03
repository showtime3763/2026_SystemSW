# 2026_SystemSW
# RV32IM Two-Pass 어셈블러 구현 및 CPUlator 검증 보고서

## 0. AI 사용 관련 정보
본 프로젝트의 특성에 따라 초기 버전의 어셈블러 스트럭쳐 빌드는 과제 파일을 분석하여 AI의 가이드를 받아 수기로 작성한 아래의 프롬프트를 통하여 Gemini 4 Neon 환경에서 생성되었다.

>AI용 프롬프트: RV32IM 어셈블러 C 프로그램 구현
>
>다음 요구사항을 충족하는 C언어 기반 RV32IM 어셈블러를 구현해 주세요.
>목표는 어셈블리 소스 파일(.s)을 입력받아 CPUlator의 RV32-DE10-Lite
>환경에서 실행할 수 있는 Raw Binary 파일(.bin)로 변환하는 것입니다.

>1. 개발 목표 및 실행 환경

>-   입력: 제한된 문법의 RISC-V 어셈블리 소스 파일(.s)
>-   출력: prog.bin (필수), prog.lst 및 심볼 테이블 (선택이지만 권장)
>-   대상: RV32IM + CSR 및 Machine-mode 관련 명령어
>-   실행 환경: CPUlator RV32-DE10-Lite
>-   바이너리 로드 주소 및 시작 PC: 0x00010000
>-   바이너리는 ELF가 아닌 Raw Binary 형식이어야 합니다.
>-   메모리 배치: .text 다음에 .data를 배치하고, 각 영역의 끝은 16바이트
>    경계로 정렬합니다. .bss는 바이너리에 포함하지 않습니다.
>-   데이터는 리틀엔디안으로 저장합니다.
>
>2. 구현 구조: Two-pass 어셈블러
>
>반드시 두 번 순회하는 구조로 구현합니다.
>
>Pass 1: 파싱 및 주소 계산
>
>-   소스 파일을 줄 단위로 읽고 라벨, 명령어, 지시어, 피연산자, 주석을
>    분석합니다.
>-   .text, .data, .bss 각각의 위치 카운터를 관리합니다.
>-   라벨과 .equ 상수, 사전 정의 심볼을 심볼 테이블에 등록합니다.
>-   일반 명령어와 가상 명령어가 실제로 차지하는 크기를 계산합니다.
>-   li는 확장 결과에 따라 4바이트 또는 8바이트, la는 8바이트로
>    계산합니다.
>-   영역 배치와 정렬을 반영하여 모든 심볼 주소를 확정합니다.
>
>Pass 2: 기계어 생성
>
>-   소스 파일을 다시 읽습니다.
>-   명령어와 지시어를 실제 바이트 데이터로 변환합니다.
>-   라벨을 심볼 테이블에서 조회하고 PC 상대 오프셋을 계산합니다.
>-   가상 명령어를 실제 명령어로 확장한 뒤 인코딩합니다.
>-   .text와 .data를 올바른 순서와 오프셋으로 결합하여 prog.bin을
>    생성합니다.
>-   .lst에는 주소, 생성된 기계어, 원본 소스 및 확장된 명령어를 기록하고,
>    마지막에 심볼 테이블을 표시하는 것을 권장합니다.
>
>3. 지원할 기본 명령어 56개
>
>R/I/S/B/U/J 형식과 시스템·CSR 명령어를 지원합니다.
>
>-   R-type 기본 정수 연산: add, sub, sll, srl, sra, slt, sltu, xor, or,
>    and
>-   R-type M 확장: mul, mulh, mulhsu, mulhu, div, divu, rem, remu
>-   I-type 산술·논리·시프트: addi, slti, sltiu, xori, ori, andi, slli,
>    srli, srai
>-   I-type 로드: lb, lh, lw, lbu, lhu
>-   I-type 간접 점프: jalr
>-   S-type 저장: sb, sh, sw
>-   B-type 분기: beq, bne, blt, bge, bltu, bgeu
>-   U-type: lui, auipc
>-   J-type: jal
>-   시스템·특권: ecall, ebreak, fence, mret, wfi
>-   CSR: csrrw, csrrs, csrrc, csrrwi, csrrsi, csrrci
>
>CSR 이름은 다음을 지원하고 숫자 주소 입력도 허용합니다: mstatus, mie,
>mtvec, mscratch, mepc, mcause, mtval, mip, mhartid.
>
>4. 가상 명령어 20개 목록 및 변환
>
>다음 목록에 있는 모든 항목을 지원합니다. 문서에는 20개라고 기재되어
>있으나 목록을 개별적으로 세면 21개이므로, 개수에 맞춰 임의로 제외하지
>말고 아래 목록을 모두 구현합니다.
>
>-   li rd, imm: 12비트 부호 있는 범위면 addi rd, x0, imm, 그 외에는
>    lui + addi
>-   la rd, symbol: auipc + addi (항상 8바이트)
>-   mv rd, rs: addi rd, rs, 0
>-   nop: addi x0, x0, 0
>-   not rd, rs: xori rd, rs, -1
>-   neg rd, rs: sub rd, x0, rs
>-   j label: jal x0, label
>-   jr rs: jalr x0, 0(rs)
>-   jal label: jal ra, label (PDF 11페이지의 표기는 오류로 간주)
>-   call label: jal ra, label
>-   ret: jalr x0, 0(ra)
>-   beqz rs, L: beq rs, x0, L
>-   bnez rs, L: bne rs, x0, L
>-   bgt a,b,L: blt b,a,L
>-   ble a,b,L: bge b,a,L
>-   bgtu a,b,L: bltu b,a,L
>-   bleu a,b,L: bgeu b,a,L
>-   csrr rd, csr: csrrs rd, csr, x0
>-   csrw csr, rs: csrrw x0, csr, rs
>-   csrsi csr, imm: csrrsi x0, csr, imm
>-   csrci csr, imm: csrrci x0, csr, imm
>
>li의 상·하위 즉시값 분리는 다음 규칙을 사용합니다.
>-hi = (imm + 0x800) >> 12 - lo = imm - (hi << 12) - lo는 -2048~2047 범위여야 합니다.
>- la도 동일한 보정 규칙을 적용하되 delta = symbol_address - current_PC를 사용합니다.
>
>5. 지원할 어셈블러 지시어
>
>-   영역: .text, .data, .bss
>-   전역 심볼: .globl, .global
>-   상수 정의: .equ
>-   데이터: .byte, .half, .word
>-   문자열: .ascii, .asciz
>-   공간 예약: .space
>-   정렬: .align
>
>세부 규칙:
>- .text, .data, .bss는 각각 독립적인 위치 카운터를 가집니다.
>- 같은 영역이 여러 번 나타나면 해당 영역의 기존 위치에서 이어서 배치합니다.
>- 소스 시작 시 영역 지정이 없으면 .text로 간주합니다.
>- .bss에서는 .space만 허용하고 초기값을 기록하는 데이터 지시어는 오류로 처리합니다.
>- .byte 허용 값: -128~255
>- .half 허용 값: -32768~65535
>- .word는 32비트 정수, 라벨 주소 또는 .equ 상수를 허용합니다.
>- .ascii는 문자열 끝에 0을 추가하지 않고, .asciz는 널 문자(0x00)를 추가합니다.
>- .space n은 n바이트를 확보하고 0으로 채웁니다.
>- .align k는 다음 주소를 2^k 바이트 경계로 정렬합니다.
>- 모든 다중 바이트 데이터는 리틀엔디안으로 기록합니다.
>
>6. 사전 정의 심볼
>
>다음 심볼을 기본 제공해야 합니다.
>- TEXT_START = 0x00010000
>-_data_start: .text 끝을 16바이트 정렬한 주소
>- _bss_start: .data 끝을 16바이트 정렬한 주소
>- _bss_end: .bss 끝 주소
>- _stack_top = 0x00040000
>
>7. 소스 문법 및 파싱
>
>한 줄의 기본 형식은
>[label:] [명령어 또는 지시어 피연산자...] [# 주석]입니다.
>- 라벨은 영문자, 숫자, _, .를 사용할 수 있으나 숫자로 시작할 수 없습니다.
>- #부터 줄 끝까지 주석으로 처리합니다.
>- 숫자는 10진수, 0x 16진수, 0b 2진수 및 음수를 지원합니다.
>- 문자 상수(예: 'A')를 지원합니다.
>- 레지스터는 x0~x31 및 ABI 이름을 모두 지원합니다.
>- ABI 이름: zero, ra, sp, gp, tp, t0~t6, s0~s11, a0~a7, fp
>- 메모리 피연산자는 imm(rs1) 형식이며 즉시값 생략 시 0으로 처리합니다.
>- 쉼표로 피연산자를 구분하고 공백·탭은 무시합니다.
>- 한 줄에 하나의 명령어만 허용합니다.
>
>지원하지 않아도 되는 문법: 수식(label+4, 2*3), %hi()·%lo(), 지역 숫자
>라벨(1:, 1b, 1f), 매크로, 한 줄의 여러 명령어 구분자 ;.
>
>8. 인코딩 및 범위 검사
>
>-   모든 기본 명령어는 32비트로 인코딩합니다.
>-   R/I/S/B/U/J 형식별 opcode, funct3, funct7, 레지스터 및 즉시값 비트
>    배치를 정확히 구현합니다.
>-   S-type 즉시값은 imm[11:5]와 imm[4:0]로 분리합니다.
>-   B-type 즉시값은 imm[12], imm[10:5], imm[4:1], imm[11] 순서에 맞춰
>    비트를 배치합니다.
>-   분기 오프셋은 target_address - current_PC로 계산하며 짝수 정렬 및
>    ±4KiB 범위를 검사합니다.
>-   일반 I-type 즉시값은 -2048~2047 범위를 검사합니다.
>-   시프트량은 0~31 범위를 검사합니다.
>-   메모리 오프셋도 해당 명령어 형식의 범위를 검사합니다.
>-   잘못된 피연산자 개수, 레지스터, 명령어, 지시어, 숫자 형식 등을
>    검출합니다.
>
>9. 오류 처리
>
>최소한 다음 오류를 검출해야 합니다.
>- 미정의 라벨 및 중복 라벨
>- 즉시값·메모리 오프셋 범위 초과
>- 분기 오프셋 범위 초과 또는 홀수 오프셋
>- 잘못된 레지스터
>- 피연산자 개수 오류
>- 알 수 없는 명령어 또는 지시어
>- 잘못된 숫자·메모리 피연산자 형식
>- .equ 재정의
>- .bss에서 허용되지 않는 지시어 사용
>
>오류 메시지에는 가능한 한 소스 파일명, 줄 번호, 오류 원인을 표시합니다.
>오류가 하나라도 있으면 불완전하거나 잘못된 prog.bin을 생성하지 마세요.
>
>10. 출력 파일
>
>prog.bin
>
>-   실제 바이트로 구성된 Raw Binary 파일이어야 합니다.
>-   .text와 정렬 패딩, .data를 포함합니다.
>-   .bss는 포함하지 않습니다.
>-   파일 오프셋은 메모리 주소 - 0x00010000입니다.
>
>prog.lst (권장)
>
>-   각 항목의 주소, 생성된 기계어, 원본 소스를 표시합니다.
>-   가상 명령어는 확장된 실제 명령어를 모두 표시합니다.
>-   마지막에 심볼 이름, 주소, 영역(T/D/B), 전역 여부(G)를 표시합니다.
>
>11. 제외 범위
>
>다음 기능은 구현하지 않아도 됩니다.
>- F/D 실수, A 원자, C 압축 명령어 확장
>- fence.i, sfence.vma, sret, S-mode CSR, H 확장, Zicbom
>- .section, .rodata, .string, .dword, .float, .double
>- .balign, .p2align, .org, 매크로, include, option, attribute
>- .comm, .lcomm, .size, .type
>- 여러 파일 어셈블, 링킹, 재배치, ELF 및 Intel HEX 출력
>
>12. 검증 목표
>
>생성한 prog.bin을 CPUlator RV32-DE10-Lite에 Raw Binary로 로드하여
>0x00010000에서 실행할 수 있어야 합니다.
>- 기본 스위치-LED 및 카운터 예제를 우선 검증합니다.
>- 이후 스톱워치, 반응 속도 측정기, VGA 공 튀기기, JTAG UART 명령 해석기 예제를 검증합니다.
>- Disassembly 결과와 prog.lst의 주소·기계어를 비교합니다.
>- CSR, 인터럽트, 타이머, 메모리 접근 및 주변장치 관련 명령어도 예제 실행으로 확인합니다.
>
>13. 코드 작성 및 답변 방식
>
>다음 원칙을 지켜 구현해 주세요.
>1. 먼저 전체 구조와 자료구조(심볼테이블, 소스 라인 정보, 영역별 바이트 배열 등)를 간단히 설명합니다.
>2. 이후 실제 컴파일 가능한 C 코드 전체를 제공합니다. 핵심 기능을 생략하거나 의사 코드로 대체하지 마세요.
>3. C 표준 라이브러리만 사용하고, 별도 라이브러리가 필요하다면 먼저 이유를 설명합니다.
>4. 함수별 역할과 복잡한 비트 연산에는 초보자가 이해할 수 있는 한국어 주석을 충분히 작성합니다.
>5. 컴파일 방법과 실행 방법, 입력·출력 파일 사용법을 제시합니다.
>6. 최소 테스트용 .s 파일과 기대 결과 또는 검증 방법을 함께 제공합니다.
>7. 요구사항을 구현하지 못한 부분이 있다면 숨기지 말고 명시합니다.
>8. 코드가 길다면 여러 파일로 분리하되 각 파일의 전체 코드를 빠짐없이 제공합니다. 단일 파일 구현이 더 적절하다면 단일 C 파일로 제공합니다.
>
>위 요구사항을 임의로 축소하거나 일반적인 RISC-V 어셈블러의 기능으로 대체하지 말고, 명시된 과제 범위를 기준으로 구현해 주세요.

이후 출력된 파일을 실행한 뒤에 예제를 통해 검증하고 오류를 해결하는 트러블슈팅 과정은 AI의 분석 문서만 받아 수기로 코드를 수정하는 방식으로 이루어졌다.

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

다음의 유튜브 링크로 예제 1번과 2번의 어셈블 과정과 실행 과정을 확인할 수 있다.

https://youtu.be/2Az6n8tDrfY

### 4.1 예제별 빌드 및 시뮬레이터 동작 검증 요약

| 테스트 예제 | 빌드 결과 및 생성 크기 | 주요 검증 명령어 및 기능 | CPUlator 실행 검증 결과 |
| :--- | :--- | :--- | :--- |
| **`asm_example1.s`** (스톱워치) | 빌드 성공 (`.text=720B`, `.data=32B`) | `csrw mtvec`, `csrs mie`, `csrsi mstatus`, `mret`, `divu`, `remu`, 타이머 IRQ 16 및 KEY IRQ 18 인터럽트 처리 | `Step Into`/`Step Over`로 트랩 핸들러 등록 확인 후 `Continue` 실행 시 `KEY0` 입력에 따라 `LEDR0` 점등 및 `HEX5-0`의 분·초·1/100초 카운트 증가, `KEY1` 입력 시 `00 00 00` 리셋 동작을 확인함 |
| **`asm_example2.s`** (반응 속도 측정기) | 빌드 성공 (`prog.bin`, `prog.lst` 정상 생성)[cite: 6] | `remu`, `mul`, `divu`, `bgeu`, `bleu`, `mtime`(`0xFF202100`) 하위 32비트 경과 시간 측정 및 `KEY0` Edgecapture 폴링[cite: 6] | 어셈블 빌드가 정상적으로 성공하였으며, `KEY0` 입력과 `mtime` 경과 틱 계산을 통한 반응 시간(`ms`) 및 조기 입력 `FAIL` 표시 로직이 반영된 바이너리가 생성됨[cite: 6] |
| **`asm_example3.s`** (VGA 공 튀기기) | 빌드 성공 (`prog.bin`, `prog.lst` 정상 생성) | `mul`, `remu`, `divu`, `bgtz`, `sh`, `lhu`, VGA 픽셀 버퍼(`0xFF203020`, `0x03F00000`) 및 문자 버퍼(`0x09000000`) 제어 | 더블 버퍼링과 수직 동기(`WAIT_VSYNC`) 대기를 통해 VGA 화면에서 8×8 사각형 공이 벽에 반사되며 이동하고, `SW2-0` 변경 시 속도 변화 및 `KEY0`/`KEY1` 입력 시 색상 순환과 바운스 카운트 리셋이 정상 동작함 |
| **`asm_example4.s`** (JTAG UART 명령 해석기) | 빌드 성공 (`prog.bin`, `prog.lst` 정상 생성) | `bltz`, `bgtu`, `bltu`, `ori`, `.asciz "\b \b"`, JTAG UART(`0xFF201000`) 폴링 송수신 및 타이머 인터럽트 | JTAG UART 터미널에서 백스페이스 편집과 에코가 정상 작동하며, `HELP`, `LED 0x155`, `HEX 1234`, `SW`, `TIMER <ms>` 명령 입력 시 보드의 `LEDR`, `HEX5-0`, `SW` 상태 출력 및 주기적 `LEDR9` 토글이 정확히 수행됨 |

### 4.2 리스팅 파일(`prog.lst`) 및 메모리 역어셈블리 대조

`prog.lst`에 기록된 `0x00010000`부터의 명령어 주소, 32비트 리틀엔디안 기계어 워드, 가상 명령어 확장 결과(`la` $\rightarrow$ `auipc` + `addi`, `li` $\rightarrow$ `lui` + `addi`), 그리고 하단 심볼 테이블의 `.text`(`T`), `.data`(`D`), `.bss`(`B`), `.equ` 상수(`A`) 및 전역 심볼(`G`) 표시가 CPUlator의 Memory 및 Disassembly 뷰와 1:1로 일치함을 확인하였다.

### 4.3 자동화 검증 스크립트(`run_verify.ps1`) 기반 통합 및 오류 주입 검증

실행 바이너리(`rv32im_as.exe`)의 정상 어셈블 산출물과 오류 처리 규격을 일관되게 재현하여 검증하기 위해 PowerShell 기반 자동화 테스트 스크립트 `run_verify.ps1`을 구성하였다. 본 검증은 **양성 테스트(Positive Testing: 정상 입력에 대한 산출물 생성 및 메모리 정렬 규격 확인)**와 **음성 테스트(Negative Testing: 잘못된 입력에 대한 오류 검출, 비(非)0 종료 코드 반환 및 바이너리 미생성 확인)**를 결합한 형태로 설계하였다.

#### 검증 케이스 및 이론적 근거

1. **정상 예제 4종 빌드 및 산출물 무결성 케이스 (`asm_example1.s` ~ `asm_example4.s`)**
   * **검증 대상:** 스톱워치(인터벌 타이머·KEY 인터럽트·`HEX5-0`), 반응 속도 측정기(`mtime` 경과 시간·`KEY0` 폴링·`HEX3-0`·JTAG UART), 공 튀기기(VGA 픽셀 버퍼 더블 버퍼링·수직 동기·문자 버퍼·`SW`/`KEY`), 명령 해석기(JTAG UART 입출력·`LEDR`/`HEX`/`SW`/`TIMER` 제어) 등 4개 어셈블리 소스의 어셈블 결과이다.
   * **이론적 근거:** 어셈블리 레이아웃 명세에 따라 출력 바이너리(`prog.bin`)는 `.text` 구간과 16바이트 경계 정렬 후 이어지는 `.data` 구간만 포함하며 `.bss` 구간은 파일에 기록하지 않는다. 따라서 유효한 `.text`/`.data` 이미지를 가진 바이너리 크기는 양수이면서 16바이트(`0x10`) 정렬 배수 조건을 만족해야 하며, 대응하는 리스팅 파일(`prog.lst`)과 바이너리 파일이 모두 생성되어야 한다.

2. **오류 주입 및 불완전 바이너리 미생성 케이스 (`err_cases.s`)**
   * **검증 대상:** 12비트 부호 있는 즉시값 범위(`-2048 ~ 2047`)를 벗어난 `addi t0, t1, 2048`, 정의되지 않은 분기 라벨 `no_label`, 피연산자 개수가 부족한 `add t2, t3`, 유효하지 않은 레지스터 `x32`를 참조한 `lw t4, 0(x32)` 등 4가지 대표 오류 패턴이다.
   * **이론적 근거:** Two-pass 어셈블러는 Pass 1 또는 Pass 2에서 구문·의미·범위 오류가 한 건이라도 발생하면 오류 메시지를 출력하고 비(非)0 종료 코드를 반환해야 하며, 불완전하거나 잘못된 기계어가 담긴 `.bin` 파일을 생성하지 않아야 한다. 또한 테스트 전 기존 대상 바이너리(`err_cases.bin`)가 잔존하는 상황을 배제하고 순수 "오류 시 미생성" 상태를 판정하기 위해 실행 직전 기존 파일을 정리하는 전처리 단계를 두었다.

#### 검증에 사용한 핵심 코드 발췌

`run_verify.ps1`에서는 UTF-8 콘솔 입출력을 설정한 뒤 `_verify_out` 작업 폴더에 예제 4종의 `.bin`/`.lst`를 생성하여 종료 코드(`$LASTEXITCODE`), 파일 존재 여부, 16바이트 정렬 크기를 검사하였고, 이어서 `err_cases.s`를 통해 오류 종료 코드와 `.bin` 미생성 여부를 검증하였다.

~~~powershell
$Examples = @("asm_example1.s", "asm_example2.s", "asm_example3.s", "asm_example4.s")
foreach ($Src in $Examples) {
    $SrcPath = Join-Path $WorkDir $Src
    $BaseName = [System.IO.Path]::GetFileNameWithoutExtension($Src)
    $BinOut = Join-Path $OutDir "$BaseName.bin"
    $LstOut = Join-Path $OutDir "$BaseName.lst"

    & $AssemblerExe $SrcPath $BinOut $LstOut
    $Code = $LASTEXITCODE

    Assert-True ($Code -eq 0) "$Src 정상 종료 (exit code = $Code)"
    Assert-True (Test-Path $BinOut) "$Src -> $BaseName.bin 생성 확인"
    Assert-True (Test-Path $LstOut) "$Src -> $BaseName.lst 생성 확인"

    if (Test-Path $BinOut) {
        $BinSize = (Get-Item $BinOut).Length
        Assert-True (($BinSize -gt 0) -and (($BinSize % 16) -eq 0)) "$BaseName.bin 크기($BinSize bytes)가 16바이트 정렬 규격에 부합"
    }
}

$ErrSrc = Join-Path $OutDir "err_cases.s"
$ErrBin = Join-Path $OutDir "err_cases.bin"
$ErrLst = Join-Path $OutDir "err_cases.lst"

if (Test-Path $ErrBin) {
    Remove-Item -Force $ErrBin
}

$ErrLines = @(
    ".text",
    "_start:",
    "    addi t0, t1, 2048      # 12비트 즉시값 범위 초과",
    "    beq  t0, t1, no_label  # 미정의 라벨",
    "    add  t2, t3            # 피연산자 개수 오류",
    "    lw   t4, 0(x32)        # 잘못된 레지스터"
)
Set-Content -Path $ErrSrc -Value $ErrLines -Encoding ASCII

$PrevErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    & $AssemblerExe $ErrSrc $ErrBin $ErrLst 2>$null | Out-Null
    $ErrCode = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $PrevErrorAction
}

Assert-True ($ErrCode -ne 0) "오류 입력 시 0이 아닌 종료 코드 반환 (exit code = $ErrCode)"
Assert-True (-not (Test-Path $ErrBin)) "오류 발생 시 err_cases.bin 미생성 또는 삭제 확인"
~~~

#### 검증 수행 및 결과 확인 방법

1. **스크립트 실행:** Windows PowerShell에서 작업 폴더(`D:\assembler_task`)로 이동한 뒤 `powershell -ExecutionPolicy Bypass -File .\run_verify.ps1` 명령으로 스크립트를 실행하였다.
2. **결과 확인:** `asm_example1.s` ~ `asm_example4.s`에 대한 정상 종료(exit code `0`), `.bin`/`.lst` 파일 생성, 16바이트 정렬 크기 조건이 모두 `[PASS]`로 출력되었으며, `err_cases.s` 실행 시 비(非)0 종료 코드 반환 및 `err_cases.bin` 미생성 조건 역시 `[PASS]`로 판정되어 최종 집계 `실패: 0`으로 검증을 완료하였다.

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

## 6. 프로젝트 파일 구성 및 설명

작업 디렉터리에서 어셈블러 구현, 테스트 및 문서화에 사용된 주요 파일들의 역할은 다음과 같다.

| 파일명 | 역할 및 주요 내용 |
| :--- | :--- |
| **`README.md`** | RV32IM Two-pass 어셈블러의 메모리 배치 사양, Two-pass 동작 원리, 단계별 트러블슈팅 과정, CPUlator 검증 결과 및 빌드·실행 절차를 정리한 종합 보고서이다. |
| **`asm_example1.s`** | DE10-Lite 스톱워치 예제 어셈블리 소스로, `0x00010000` 적재를 전제로 50 MHz 인터벌 타이머(IRQ 16, 10 ms)와 KEY 포트(IRQ 18) 인터럽트를 활용해 `HEX5-0`에 분·초·1/100초를 표시하고 `KEY0`/`KEY1`로 시작·정지 및 리셋을 수행한다[cite: 2]. |
| **`asm_example2.s`** | DE10-Lite 반응 속도 측정기 예제 어셈블리 소스로, `KEY0` 입력 후 `mtime`(`0xFF202100`) 하위 32비트 기반 1~4초 임의 지연 뒤 `LEDR9`를 점등하고, `KEY0` 반응 시간(`ms`)을 `HEX3-0`과 JTAG UART에 출력하거나 조기 입력 시 `FAIL`을 표시한다[cite: 6]. |
| **`asm_example3.s`** | DE10-Lite VGA 공 튀기기 예제 어셈블리 소스로, 160×120 RGB565 픽셀 버퍼(`0xFF203020`, `0x03F00000`) 더블 버퍼링과 수직 동기(`WAIT_VSYNC`)로 8×8 공을 이동시키고, 80×60 문자 버퍼(`0x09000000`) 및 `SW2-0`·`KEY0`·`KEY1` 입력을 처리한다[cite: 4]. |
| **`asm_example4.s`** | DE10-Lite JTAG UART(`0xFF201000`) 명령 해석기 예제 어셈블리 소스로, 폴링 수신·에코·백스페이스(`\b`)를 지원하며 `HELP`, `LED`, `HEX`, `SW`, `TIMER` 명령을 해석해 LED, `HEX5-0`, 스위치 상태 및 타이머 인터럽트 기반 `LEDR9` 토글을 제어한다[cite: 5]. |
| **`rv32im_as.c`** | C 표준 라이브러리 기반으로 구현된 Two-pass RV32IM 어셈블러 소스 코드로, 심볼 테이블 관리, 상·하위 20/12비트 즉시값 분할, 상수 수식 평가, 가상 명령어 확장, `prog.bin` 및 `prog.lst` 생성 기능을 담당한다. |
| **`rv32im_as.exe`** | `rv32im_as.c`를 Visual Studio(MSVC) 또는 C 컴파일러로 빌드하여 생성한 Windows 실행 파일로, 명령줄(PowerShell / 명령 프롬프트)에서 `.s` 어셈블리 소스를 입력받아 `prog.bin`과 `prog.lst`를 출력한다. |
| **`run_verify.ps1`** | `asm_example1.s` ~ `asm_example4.s`의 정상 빌드, `.bin`/`.lst` 생성 및 16바이트 정렬 크기 검증과 `err_cases.s` 오류 주입 테스트(비(非)0 종료 코드 및 `.bin` 미생성 확인)를 자동화한 PowerShell 검증 스크립트이다. |
