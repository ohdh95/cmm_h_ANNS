# Cylon+ NAND 읽기 중첩 본 실험

NAND 서비스 이벤트의 채널·LUN·plane·block·page를 전체 10회에서 확인했다.

4 KiB 읽기를 발행하는 워커 4개로 순차·동시를 교차 순서로 다섯 쌍 측정했다. 매 실행은 4,096배치와 매핑된 NAND 읽기 16,384건을 포함한다. 모든 실행에서 prefetch 읽기, bypass, pending join, 쓰기는 0이었다.

| 모드 | 배치 평균 ± 표준편차 (µs) | p50 (µs) | p95 (µs) | p99 (µs) | NAND 서비스 중첩도 평균 ± 표준편차 |
| --- | ---: | ---: | ---: | ---: | ---: |
| seq | 210.273 ± 0.390 | 208.971 | 215.000 | 221.033 | 1.000 ± 0.000 |
| par | 68.578 ± 0.307 | 66.604 | 75.119 | 95.411 | 3.248 ± 0.016 |

동시 발행의 게스트 배치 지연은 순차 발행보다 **67.39%** 감소했다. 게스트 배치 지연은 같은 게스트 시계에서 계산했다. 중첩도는 QEMU 모델의 서비스 구간 길이 합을 구간 합집합 길이로 나눈 값이다. p50·p95·p99는 모드별 20,480배치에서 계산했다. DRAM 제어 비용과 trace on/off 스모크 결과는 요약 CSV에 함께 기록했다.

새 FTL에서 후보 페이지 32,768개를 기록했다. 이는 NAND 라인 두 개 분량이며, GC 개시 임계값은 전체 1,536개 라인의 75% 사용이다. 측정 중 장치 쓰기는 0회였다.

기존 게스트가 ACPI 종료를 처리하지 않아 첫 VM 전환이 시간 초과됐다. 게스트와 가상 디스크를 동기화한 뒤 기존 QEMU를 종료하고 qcow2를 보존했다. 본 측정은 별도 qcow2 오버레이에서 시작했다.

- [요약](summary.csv), [실행별](runs.csv), [반복쌍별](pairs.csv)
- [논문 결과 문안](paper-results.md)
- [환경](environment.json), [검증](verification.json), [출처와 원본 체크섬](provenance.json)
- [벤치마크 소스](https://github.com/ohdh95/cmm_h_ANNS/tree/bf9844ef74f1fb2963a789b7af7d7ff7684ad5ab/ivb_microbench)
- [원본 트레이스·타임스탬프·카운터 다운로드](https://github.com/ohdh95/cmm_h_ANNS/releases/tag/ivb-read-overlap-2026-12-04-full-ppa)
