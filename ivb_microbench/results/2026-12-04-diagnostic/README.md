# Cylon+ NAND 읽기 중첩 진단 실험

기존 Cylon+ 계측판의 진단 결과다. NAND 읽기마다 채널과 LUN을 확인했으며, block과 page 필드는 비어 있다.

4 KiB 읽기를 발행하는 워커 4개로 순차·동시를 교차 순서로 다섯 쌍 측정했다. 매 실행은 4,096배치와 매핑된 NAND 읽기 16,384건을 포함한다. 모든 실행에서 prefetch 읽기, bypass, pending join, 쓰기는 0이었다.

| 모드 | 배치 평균 ± 표준편차 (µs) | p50 (µs) | p95 (µs) | p99 (µs) | NAND 서비스 중첩도 평균 ± 표준편차 |
| --- | ---: | ---: | ---: | ---: | ---: |
| seq | 211.059 ± 0.084 | 209.926 | 215.694 | 221.379 | 1.000 ± 0.000 |
| par | 70.156 ± 2.191 | 68.368 | 76.109 | 83.516 | 3.113 ± 0.037 |

동시 발행의 게스트 배치 지연은 순차 발행보다 **66.76%** 감소했다. 게스트 배치 지연은 같은 게스트 시계에서 계산했다. 중첩도는 QEMU 모델의 서비스 구간 길이 합을 구간 합집합 길이로 나눈 값이다. p50·p95·p99는 모드별 20,480배치에서 계산했다. DRAM 제어 비용과 trace on/off 스모크 결과는 요약 CSV에 함께 기록했다.

초기 실행은 게스트 커널의 THP 비활성화 경로와 NUMA 노드 비트마스크 검사에서 중단됐다. 프로세스 단위 THP 설정과 커널이 수용하는 mbind 비트마스크를 적용한 뒤 새 측정으로 재시작했다. 세 번의 중단 로그를 원본 자료에 보존했다.

- [요약](summary.csv), [실행별](runs.csv), [반복쌍별](pairs.csv)
- [환경](environment.json), [검증](verification.json), [출처와 원본 체크섬](provenance.json)
- [벤치마크 소스](https://github.com/ohdh95/cmm_h_ANNS/tree/bf9844ef74f1fb2963a789b7af7d7ff7684ad5ab/ivb_microbench)
- [원본 트레이스·타임스탬프·카운터 다운로드](https://github.com/ohdh95/cmm_h_ANNS/releases/tag/ivb-read-overlap-2026-12-04-diagnostic)
