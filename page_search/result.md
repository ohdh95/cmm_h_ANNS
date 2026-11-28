# SSD 및 CMM-H Page Search 실험 결과

작성: 2026-11-28T13:44:52+09:00. **40µs 설정의 필수 실험0–3, 별도 읽기 진단 및 실행 모델 분석을 완료했다.** 실제 VM의20/80µs 민감도, 추가 ANNS W/σ/데이터셋 스윕과 새로운 비동기 CMM-H 설계는 이번 완료 범위에 포함하지 않는다.

## 주요 결과

Beam L300의 Recall@10 **96.710%**에 대해 Page **L168**, Recall **96.752%**를 사용했다. 차이는 **+0.042 percentage point**로 ±0.1pp 이내다. 모든 본 조건은 동일10,000query·3회, Trace OFF다.

- SSD A→B 지연 감소율: **57.65%**.
- CMM-H D→F 지연 감소율: **-2.98%**.
- Pipeline OFF→ON 지연 감소율: SSD **52.55%**, CMM-H **8.31%**.

감소율은 `(1 − candidate/baseline) × 100`이며 **음수는 지연 증가**다. 두 환경의 절대 지연이나 감소율 차이를 동일 NAND 하드웨어의 인과적 우열로 해석하지 않는다. 아래 SD는 세 전체 pass의 표본 표준편차이며 신뢰구간이나 유의성 검정 결과가 아니다.

## 조건 및 대표 결과

A=SSD Beam, B=SSD Page pipeline ON, C=SSD Page OFF, D=CMM-H Beam, E=CMM-H Page OFF, F=CMM-H Page ON. CMM-H는 메인1개가 직접 load하고 beam helper3개가 나머지를 읽는다. **파이프라인 계산용 helper는0개**다.

| ID | L | Recall@10 % | Mean ± SD ms | Logical/q | SSD I/O/q | Model NAND/q | Exact/q | PQ/q | Extra/q |
|---|---|---|---|---|---|---|---|---|---|
| A | 300 | 96.710 | 10.574 ± 0.197 | 327.37 | 227.51 | N/A | 327.4 | 10,149.6 | 0.0 |
| B | 168 | 96.752 | 4.479 ± 0.012 | 158.22 | 139.02 | N/A | 2,531.5 | 63,881.9 | 2,373.2 |
| C | 168 | 96.752 | 9.439 ± 0.019 | 158.22 | 139.02 | N/A | 2,531.5 | 63,881.9 | 2,373.2 |
| D | 300 | 96.710 | 6.921 ± 0.083 | 327.37 | N/A | 226.64 | 327.4 | 10,149.6 | 0.0 |
| E | 168 | 96.752 | 7.773 ± 0.062 | 158.22 | N/A | 139.02 | 2,531.5 | 63,881.9 | 2,373.2 |
| F | 168 | 96.752 | 7.127 ± 0.133 | 158.22 | N/A | 139.02 | 2,531.5 | 63,881.9 | 2,373.2 |

| 비교 | 지연 감소율 % | 논리 요청 감소율 % | Recall 차이 pp |
|---|---|---|---|
| SSD Page vs Beam | 57.65 | 51.67 | 0.042 |
| CMM-H Page vs Beam | -2.98 | 51.67 | 0.042 |
| CMM-H OFF Page vs Beam | -12.31 | 51.67 | 0.042 |
| SSD pipeline | 52.55 | 0.00 | 0.000 |
| CMM-H pipeline | 8.31 | 0.00 | 0.000 |

SSD I/O는 소프트웨어 캐시 미스 뒤 제출한 host I/O 수다. 실제 SSD 물리 NAND 읽기 수는 계측하지 않았으므로 N/A다. CMM-H NAND는 Cylon 모델이 발행한 읽기 수다. 논리 요청 수에는 Beam의 같은 페이지 중복 요청이 포함된다.

## Recall–Latency 곡선

곡선 cohort: cmmh-primary-a1, ssd-primary-a1. 대표 지점 cohort: cmmh-matched-final-a1, ssd-matched-final-a1. 기본 곡선과 추가 대표 측정이 있으면 서로 구분한다. 곡선 본 측정156회, 추가 대표 측정18회다.

### SSD Recall–Latency

| L | Beam Recall % | Page Recall % | A mean ± SD ms | B mean ± SD ms | C mean ± SD ms |
|---|---|---|---|---|---|
| 50 | 81.215 | 88.410 | 3.078 ± 0.518 | 2.161 ± 0.104 | 4.036 ± 0.084 |
| 100 | 89.438 | 94.158 | 4.657 ± 0.408 | 3.139 ± 0.060 | 6.299 ± 0.064 |
| 150 | 92.958 | 96.267 | 6.247 ± 0.271 | 4.137 ± 0.051 | 8.583 ± 0.051 |
| 178 | N/A | 96.963 | N/A | 4.758 ± 0.036 | 9.909 ± 0.110 |
| 200 | 94.761 | 97.357 | 7.800 ± 0.269 | 5.914 ± 1.295 | 10.856 ± 0.023 |
| 250 | 95.921 | 98.021 | 9.384 ± 0.260 | 6.179 ± 0.047 | 13.130 ± 0.087 |
| 300 | 96.710 | 98.417 | 10.958 ± 0.200 | 7.187 ± 0.025 | 15.307 ± 0.048 |
| 350 | 97.244 | 98.711 | 12.674 ± 0.035 | 8.194 ± 0.087 | 17.517 ± 0.021 |
| 400 | 97.664 | 98.907 | 14.268 ± 0.039 | 9.193 ± 0.082 | 19.774 ± 0.072 |
### CMM-H Recall–Latency

| L | Beam Recall % | Page Recall % | D mean ± SD ms | E mean ± SD ms | F mean ± SD ms |
|---|---|---|---|---|---|
| 50 | 81.215 | 88.410 | 1.759 ± 0.140 | 3.363 ± 0.102 | 3.078 ± 0.100 |
| 100 | 89.438 | 94.158 | 2.764 ± 0.098 | 5.170 ± 0.074 | 4.718 ± 0.075 |
| 150 | 92.958 | 96.267 | 3.815 ± 0.075 | 7.036 ± 0.013 | 6.426 ± 0.132 |
| 178 | N/A | 96.963 | N/A | 8.050 ± 0.003 | 7.323 ± 0.002 |
| 200 | 94.761 | 97.357 | 4.856 ± 0.068 | 9.013 ± 0.277 | 8.033 ± 0.007 |
| 250 | 95.921 | 98.021 | 5.906 ± 0.072 | 10.657 ± 0.021 | 9.678 ± 0.014 |
| 300 | 96.710 | 98.417 | 6.956 ± 0.070 | 12.462 ± 0.001 | 11.305 ± 0.006 |
| 350 | 97.244 | 98.711 | 8.109 ± 0.095 | 14.279 ± 0.002 | 12.949 ± 0.004 |
| 400 | 97.664 | 98.907 | 9.114 ± 0.014 | 16.086 ± 0.003 | 14.584 ± 0.004 |

## Pipeline 및 원인 분석

동일 알고리즘/L의 결과 ID·거리는 bitwise 일치하고, query별 논리 요청·exact/PQ 계산·확장 횟수도 SSD/CMM-H, ON/OFF 및 반복 간 일치했다. SSD FIFO의 query별 hit/miss/제출/삽입/퇴거 카운터도 반복 및 ON/OFF 간 일치했다. 별도100query·3회 Trace에서 frontier 선택과 seed/extra 확장 순서를 비교하고 실행 순서를 검증했다.

SSD ON은 제출→이전 페이지 계산→완료 수거 순서다. CMM-H ON은 helper dispatch 및 **메인 load 완료 후** 이전 페이지 계산을 수행하고 남은 helper를 기다린다. OFF는 완료 대기 뒤 이전 페이지 계산을 수행한다.

| ID | Prepare/submit µs | Previous µs | Cached µs | Wait µs | Seed µs | Other µs |
|---|---|---|---|---|---|---|
| A | 1,317.39 | 0.00 | 27.07 | 5,954.14 | 2,341.74 | 934.05 |
| B | 190.92 | 3,058.01 | 2.90 | 153.88 | 302.79 | 770.15 |
| C | 336.42 | 4,563.18 | 5.07 | 2,786.22 | 427.67 | 1,320.12 |
| D | 3,451.77 | 0.00 | 11.97 | 2,235.08 | 896.37 | 325.75 |
| E | 2,077.99 | 3,744.71 | 5.62 | 707.60 | 348.76 | 888.35 |
| F | 2,076.42 | 3,779.82 | 5.62 | 27.70 | 352.22 | 885.68 |

각 행은 query당 wall time이며 전체 지연의 비중첩 단계 합이다. CMM-H prepare에는 메인 load가 포함된다. Previous phase에는 메모리 재접근 stall이 포함될 수 있어 순수 계산 비용으로 부르지 않는다.

| 조건 | 읽기 빔 수 | Tail mean µs | Tail median µs | Tail p95 µs | Union overlap µs/q | Tail 활용 % |
|---|---|---|---|---|---|---|
| E | 12507 | 11.350 | 8.085 | 40.612 | 0.000 | 0.00 |
| F | 12507 | 11.162 | 8.169 | 40.685 | 412.822 | 88.71 |

`Tail=max(0,last_helper_end−main_end)`이며 helper가 없는 빔은0이다. 중첩은 읽기 준비 구간들의 합집합과 이전 페이지 계산 구간의 교집합으로 계산해 helper 간 중복을 합산하지 않았다. Tail 활용률은 이 교집합 합계/Tail 합계다. 이 값들은 별도 Trace의 응용 계층 시간이며 NAND service 시간이나 전체10k 성능 결과가 아니다. SSD submit–collect 구간은 실제 I/O 완료 시각이 없어 중첩의 상한 지표로만 사용한다.

### 캐시 재접근과 계측 범위

| 조건/반복 | Unique selected pages | Model NAND reads | Resident at end | NAND−unique |
|---|---|---|---|---|
| D/r1 | 24656 | 24656 | 24656 | 0 |
| E/r1 | 15249 | 15249 | 15249 | 0 |
| F/r1 | 15249 | 15249 | 15249 | 0 |
| E/r2 | 15249 | 15249 | 15249 | 0 |
| F/r2 | 15249 | 15249 | 15249 | 0 |
| D/r2 | 24656 | 24656 | 24656 | 0 |
| F/r3 | 15249 | 15249 | 15249 | 0 |
| D/r3 | 24656 | 24656 | 24656 | 0 |
| E/r3 | 15249 | 15249 | 15249 | 0 |

Cold boundary의 resident0 및 Next-N0을 검증했다. 위 짧은 Trace에서 NAND−unique가0이면 고유 선택 페이지 수를 넘는 추가 NAND 읽기가 관측되지 않았다는 뜻이다. 전체10k의 단계별 재접근 miss 부재를 증명하지 않는다. 게스트와 장치 시계를 동기화하지 않았으므로 main/helper별 hit/miss 및 이전 페이지 단계의 NAND miss를 직접 분류하지 않았다. 장치 NAND 서비스·LUN·동시성 원본은 각 진단의 `device-trace.csv`와 `device-analysis.json`에 별도로 보존했다.

| ID | Trace ON/OFF 지연 차이 % (3회 범위) |
|---|---|
| A | 12.09 ~ 13.21 |
| B | -9.11 ~ 12.02 |
| C | -8.56 ~ 5.10 |
| D | 10.46 ~ 12.21 |
| E | 13.01 ~ 30.18 |
| F | 12.09 ~ 13.71 |

Trace ON/OFF 비교는 동일100query 진단이며 주 성능 수치는 모두 OFF다. 계측 자체의 영향을 포함한다.

### CPU 비용

| ID | Search thread µs/q | Active helpers µs/q | Helper 수 |
|---|---|---|---|
| A | 5,666.20 | 0.00 | 0 |
| B | 4,408.84 | 0.00 | 0 |
| C | 6,961.09 | 0.00 | 0 |
| D | 4,951.84 | 9,396.63 | 3 |
| E | 7,212.80 | 5,882.67 | 3 |
| F | 7,121.24 | 5,860.16 | 3 |

Helper CPU는 active task만 포함한다. guest CPU time은 순수 연산이나 에뮬레이터 전체 비용이 아니며, 별도 수집한 host QEMU CPU와 더하지 않는다. T1 보고서에는 QPS를 사용하지 않았다.

## 4KiB 읽기 진단

같은 그래프의 처음4,096페이지에서 seed20261127로 중복 없는200배치를 선택하고 같은 순서로 재읽었다. W1/2/4/8, 각각3회·총600배치다. SSD는 실제 검색 그래프 파일에 O_DIRECT/AIO를 수행했다. CMM-H는 해당16MiB 바이트열을 그대로 staging하고 유효4KiB 범위의 cache line마다 byte load를 수행했다. CMM-H만 device cold reset 및 warm NAND0을 검증했으며, SSD 펌웨어 캐시 상태는 통제하지 않았다.

| Backend | W | 상태 | Mean ± SD µs | Pooled median µs | Pooled p95 µs | 최대 µs | Model NAND 총합 |
|---|---|---|---|---|---|---|---|
| cmmh | 1 | 첫 접근 | 58.563 ± 6.633 | 53.067 | 54.881 | 2,590.310 | 600 |
| cmmh | 1 | 재읽기 | 0.955 ± 0.046 | 0.942 | 1.169 | 4.977 | 0 |
| cmmh | 2 | 첫 접근 | 61.688 ± 1.157 | 59.709 | 66.130 | 189.223 | 1,200 |
| cmmh | 2 | 재읽기 | 7.990 ± 0.875 | 6.995 | 17.648 | 66.256 | 0 |
| cmmh | 4 | 첫 접근 | 109.948 ± 58.427 | 72.701 | 104.630 | 20,465.440 | 2,400 |
| cmmh | 4 | 재읽기 | 15.115 ± 2.759 | 15.906 | 22.250 | 73.445 | 0 |
| cmmh | 8 | 첫 접근 | 97.843 ± 1.883 | 88.857 | 114.646 | 600.115 | 4,800 |
| cmmh | 8 | 재읽기 | 21.674 ± 0.770 | 20.703 | 32.006 | 58.884 | 0 |
| ssd | 1 | 첫 접근 | 82.346 ± 24.411 | 71.645 | 166.895 | 317.813 | N/A |
| ssd | 1 | 재읽기 | 73.673 ± 33.142 | 66.787 | 176.489 | 312.889 | N/A |
| ssd | 2 | 첫 접근 | 84.598 ± 28.732 | 72.626 | 184.116 | 305.249 | N/A |
| ssd | 2 | 재읽기 | 84.023 ± 23.585 | 72.716 | 175.302 | 266.484 | N/A |
| ssd | 4 | 첫 접근 | 105.815 ± 31.170 | 79.740 | 198.566 | 297.173 | N/A |
| ssd | 4 | 재읽기 | 117.354 ± 41.089 | 97.238 | 218.034 | 352.955 | N/A |
| ssd | 8 | 첫 접근 | 120.434 ± 28.300 | 94.428 | 210.034 | 372.864 | N/A |
| ssd | 8 | 재읽기 | 135.051 ± 23.253 | 114.245 | 230.026 | 426.073 | N/A |

1ms 초과 model completion observation lag가 2개 배치에서 관측되었다. 최대 관측 지연은 20.005ms다. **이상치를 제거하지 않았다.** 첫 cohort W4의 두 번째 배치는20.465ms였고 완료 관측 지연20.005ms가 함께 기록되었다. 구체적인 OS 스케줄링 원인을 단정하지 않는다. SSD 최초 표본에는 출력 버퍼의 최초 page pin/fault 비용이 포함될 수 있다. Host-visible 읽기 지연은 실제 NAND tR이 아니다.

## 단순 실행 모델

동일 SSD B Trace의 빔 선택 및 previous/seed 단계 시간을 고정하고 `max(R,C)+S`, `R+C+S`, `max(R,M+C)+S`를 비교했다. R=20/40/80µs 및 M/R=0/0.25/0.5/0.75/1을 **가정**했다. 모든 선택 읽기는 miss, 서로 독립적으로 병렬 완료한다고 놓았다. Dispatch, cache 재접근, empty-read iteration 및 기타 비용은 제외했다. CMM-H EPT 관측 지연을 NAND 입력으로 쓰지 않았다. 이는 요청 실행 순서를 설명하는 계산 모델이며 실제20/80µs VM 실험이나 실제 CMM-H 성능 예측이 아니다.

## 환경·재현 및 제한

- BIGANN360M uint8×128, MARGO, R31, K10, T1, W4, σ1.0. 노드 캐시/navigation/SQ/Next-N OFF. 한 record256B, 페이지당16개, 동일 partition/PQ/query/GT 사용.
- SSD 소프트웨어 캐시4,915MiB,4KiB,16-way FIFO. file-page-ID modulo set count; hit은 FIFO 순서를 바꾸지 않는다. 동시 중복 miss는 병합하지 않으며 batch 완료 수거 뒤 제출 순서로 삽입한다. Caller buffer는 캐시 eviction과 독립적이다. CMM-H cache도4,915MiB/16-way FIFO지만 physical LPN indexing과 장치 완료 순서를 사용하므로 cache contents가 같다고 주장하지 않는다.
- CPU Intel Xeon Gold6442Y,2socket×24core/SMT2. 본 SSD main=hostCPU2/mem0, VM pause 상태. CMM-H main=guest0→host2, helpers=guest1/2/3→host3/4/5. Guest96GiB DRAM, CXL GPA0x2290000000부터96GiB, graph85.8GiB는 guestNUMA1. 같은 retained process의 PFN과 affinity를 pass마다 확인했다.
- Host kernel6.4.6-cylon-dualslot-fix, ext4/LVM, NVMe2 Samsung MZ3LO3T8HCJR-00A07 firmwareOPPA4B5Q. 실제 micro W1의200개4KiB 요청과 nvme2c2n1의200read/1,600sector 증가가 일치했다. NVMe scheduler none. CPU governor schedutil/intel_cpufreq,0.8–4.0GHz; 주파수를 고정하지 않았다. Firmware data cache는 초기화하거나 확인하지 못했다.
- Cylon helper-support v2 commit `4f6fbc42e829e19ee18e87f686f6b2e36171a321`와 기록된 instrumentation patch.96GiB NAND,4KiB,8channels/64LUNs,40µs, Next-N0. 모델 예약 시각과 host 완료 관측을 구분하며 channel transfer는 모델링하지 않는다. 실제 CPU OoO/MLP와 EPT fault 실행 방식은 다르다.
- Search 기준은 공개 `ef9c4846ebfda64d0a03a6d8485a2baa42862aec`. **측정 binary에는 별도 local host-cache 및 GO/SAVE/retained-pass 계측 변경이 포함된다.** 검색 후보/확장 루프는 보존했다. ANN SHA256: `ef4a6bd044bcbe75b712507666fb1790e4efcfd204e56a5f4e380dac47dd5d68`. 기준 CTest3/3, 실험 코드 CTest4/4 및 host/VM 동등성 검증 통과. 호스트·게스트·frozen ANN binary hash가 일치했다.
- 초기 SSD 무캐시 smoke의 지연은 사용자 cache drop과 겹쳤는지 확정할 수 없어 최종 비교에서 제외했다. CPU24에서 수행한 캐시 통제 예비 지연도 CPU2 본 측정과 합산하지 않았다. 검색 정확도 증거는 보존했다. 에이전트는 host 전역 cache drop, compaction, kernel 변경이나 sudo 자동 연장을 수행하지 않았다.
- 처음1,000개 query 튜닝은 전체10,000개 평가와 겹친다. 추가 Recall 미세 조정이 수행됐으면 전체 query 결과를 사용하므로 독립적인 평가로 주장하지 않는다. 같은 query 순서와 cold logical cache를 반복하고 조건 순서를 회전했다. SSD 내부 cache, 동적 주파수, bare-metal/VM 차이는 남는 제한이다.

### 실행 자료

Raw: `/home/ohdh95/graduate_work/results/raw/ISPASS-07-PageSearch/pipeline-af-20261127-a1`. Source/binary snapshot은 `frozen`, `frozen-primary-automation` 및 micro 보충 snapshot에 있다. 입력 대형 파일은 기존 checksum/provenance를 재사용했고 문서화를 위한 전체 hash/readback은 수행하지 않았다. Query/GT 소형 hash 및384개 레코드 위치를 검증했다.

주 실행: `scripts/run-page-pipeline-retained.py --backend cmmh|ssd --label <fresh> --plan <saved JSON> --host-cpu 2`. 실제 argv, cache reset/NAND boundary, placement, query별 CSV, ID/거리와 상태 파일은 각 raw cohort에 있다. 분석은 `scripts/analyze-page-pipeline-results.py`, `analyze-page-pipeline-micro.py`, 본 문서는 `write-page-pipeline-report.py`가 생성한다.

이 브랜치에 추가한 파일은 사용자 요청에 따라 **`page_search/result.md` 하나**다. 실험용 변경 소스와 큰 raw/PDF는 서버에 보존했으며 이 결과 commit에 포함하지 않는다.

논문용 PDF/CSV/JSON 위치: `/home/ohdh95/CMM-H_기반_ANNS_분석/ispass_2027/07_page_search/pipeline_experiment_20261127/data/final`.

1. `figure1-recall-latency.pdf`: Recall–Latency.
2. `figure2-normalized-page-effect.pdf`: Beam 대비 요청·지연·backend별 읽기 수.
3. `figure3-pipeline-effect.pdf`: ON/OFF와 반복 SD.
4. `figure4-phase-breakdown.pdf`: 단계별 wall time.
5. `figure5-main-helper-tail.pdf`: 실제 Trace 예시, Tail CDF, union overlap.
6. `figure6-execution-model.pdf`: 가정한 동일 읽기 입력의 실행 모델.

`table1.csv`, `aggregate.csv`, `comparisons.csv`, `trace-overhead.csv`, `execution-model.csv`, `micro-summary.csv/json`과 동등성 검증 JSON을 함께 보존한다.


---

# FEMU SSD / CMM-H Page Search 후속 실험 결과

2026-11-28 요청한 계획의 Phase 1–2를 완료했다. 선행 native SSD 실험과 분리한 코호트 `femu-af-20261128-a1`이다. 양쪽 NAND read 20/40/80µs는 실제 실행한 설정이다. 대표 지점은 Beam L300, Page L168; Recall 차이는 ±0.1 percentage point 이내다.

A=FEMU Beam, B=FEMU Page pipeline ON, C=FEMU Page OFF, D=CMM-H Beam, E=CMM-H Page OFF, F=CMM-H Page ON. 본 측정은 동일10000query·조건별3회, Trace OFF다. 메인1+beam helper3이며 pipeline 전용 helper는 없다. 결과 ID·거리·work counter 및 진단 Trace의 선택/확장 순서 동등성을 검증했다.

## 40µs 대표 결과

| ID | L | Recall % | Mean ± SD ms | Logical/q | NVMe I/O/q | Model NAND/q | Exact/q | PQ/q | Extra/q |
|---|---|---|---|---|---|---|---|---|---|
| A | 300 | 96.710 | 6.024 ± 0.031 | 327.37 | 227.51 | 227.51 | 327.4 | 10149.6 | 0.0 |
| B | 168 | 96.752 | 5.402 ± 0.250 | 158.22 | 139.02 | 139.02 | 2531.5 | 63881.9 | 2373.2 |
| C | 168 | 96.752 | 7.306 ± 0.295 | 158.22 | 139.02 | 139.02 | 2531.5 | 63881.9 | 2373.2 |
| D | 300 | 96.710 | 7.187 ± 0.280 | 327.37 | N/A | 226.67 | 327.4 | 10149.6 | 0.0 |
| E | 168 | 96.752 | 7.661 ± 0.009 | 158.22 | N/A | 139.03 | 2531.5 | 63881.9 | 2373.2 |
| F | 168 | 96.752 | 6.964 ± 0.005 | 158.22 | N/A | 139.03 | 2531.5 | 63881.9 | 2373.2 |

## 실제 NAND read 지연 민감도

| tR µs | 비교 | 지연 감소율 % | 논리 요청 감소율 % | 모델 NAND 감소율 % |
|---|---|---|---|---|
| 20 | FEMU Page/Beam | -21.62 | 51.67 | 38.90 |
| 20 | CMM-H Page/Beam | -16.08 | 51.67 | 38.66 |
| 20 | FEMU pipeline | 13.91 | 0.00 | 0.00 |
| 20 | CMM-H pipeline | 7.57 | 0.00 | 0.00 |
| 40 | FEMU Page/Beam | 10.33 | 51.67 | 38.90 |
| 40 | CMM-H Page/Beam | 3.11 | 51.67 | 38.66 |
| 40 | FEMU pipeline | 26.06 | 0.00 | 0.00 |
| 40 | CMM-H pipeline | 9.11 | 0.00 | 0.00 |
| 80 | FEMU Page/Beam | 36.53 | 51.67 | 38.90 |
| 80 | CMM-H Page/Beam | 29.07 | 51.67 | 38.66 |
| 80 | FEMU pipeline | 36.23 | 0.00 | 0.00 |
| 80 | CMM-H pipeline | 13.46 | 0.00 | 0.00 |

감소율은 `(1 − candidate / baseline) × 100`이며 음수는 지연 증가다. SD는 전체 pass 사이 표본 표준편차다. 반복 쿼리들을 독립 실험 반복으로 취급하지 않는다.

## 환경과 검증

- 같은 호스트에서 VM을 순차 실행했다. Xeon Gold6442Y, host kernel6.4.6-cylon-dualslot-fix, guest6.4.6,16vCPU·일반DRAM96GiB·node0. 메인 guest0→host2, beam helpers guest1–3→host3–5, FTLhost12, pollershost13–20. 주파수 정책은 통제하지 않았다.
- NAND geometry는96GiB,4KiB/page,8channels×8LUNs,256pages/block,1536blocks/plane,1plane/LUN이다. 논리/물리 모델 용량이 같다(OP0%). 프로그램200µs·erase2000µs·channeltransfer0이다. 정확한 유효 값과 namespace 크기는 runtime JSON에 보존했다.
- FEMU는 기존 CylonFEMU의 같은 FTL/NAND scheduling 기반을 사용한다. 별도 실험 worktree에서 일반 anonymous DRAM backing, 기반 FEMU의 BBSSD 쓰기 매핑, NAND 계측만 추가했다. 원본 CXL 전용 backend와 BBSSD write path는 일반 NVMe 실험에 바로 사용할 수 없었다. CMM-H는 기존 capability 적용 binary를 그대로 사용했다. 소스 차이와 build SHA를 보존했다.
- FEMU backing RAM은 저장 매체 데이터 보존용이다. 장치 읽기 캐시는 사용하지 않으며, 소프트웨어 캐시 우회 재읽기가 다시 NAND 서비스를 발생시킴을 검증했다. 그래프는 fresh FEMU namespace의ext4에 배치하고 읽기 전용으로 remount했다. 입력384개 이상 페이지의 byte 비교 및 filefrag, O_DIRECT FD를 확인했다. 기존 전체 입력 provenance를 재사용했으며 대형 파일 전체 해시는 다시 계산하지 않았다.
- SSD guest 소프트웨어 캐시와 CMM-H 장치 캐시는 데이터4915MiB,4KiB·16wayFIFO다. SSD는 파일 페이지 modulo78640, 제출 순서로 completion 후 fill, 중복 in-flight 요청 병합 없음. CMM-H는 물리LPN 기반 set·pending-fill 병합·FTL 처리 순서라는 차이가 있다. 캐시 용량 일치가 매핑/병합 동작 일치를 뜻하지 않는다.
- 각 측정은 로드·staging·캐시 초기화가 끝난 GO gate부터 SEARCH_MEASURED까지다. 출력 저장 및 카운터 수집은 구간 밖이다. CMM-H20/80은 legacy delay-restore가40µs로 되돌리는 문제를 피하려고 설정 지연을 유지한 채 staging했다. 40µs는 기존 fast staging 뒤40/200/2000 복원을 사용했다.
- 모델 NAND reads는 실제 서비스 스케줄링에서 센 값이다. FEMU NVMe 제출 I/O·파일시스템 요청·논리 요청과 구분한다. 진단 구간의 NAND 서비스 길이가 설정tR와 맞는지 검증했다. FEMU 측정 중 write/GC/erase/unmapped read는0이었다. CMM-H의 기존 카운터는 mapped demand/prefetch/unmapped allocation이며, 모든 GC NAND 작업을 포함하는 별도 총량 카운터는 없다. 읽기 전용 구간의 GC 경로/소스 조건을 함께 기록한다.
- 동일/독립 LUN probe는 동일1024페이지 pool에서 각 allocation의1024개 단일 요청을 먼저 측정하여 실제 매핑을 얻고, 그 매핑에 맞춰 batch를 선택한다. 두 장치의 매핑이 다르므로 선택되는 파일 offset도 다를 수 있다. micro의 Trace ON 1회는 검증용이고 OFF2회를 시간 비교에 썼다. ANNS 본 측정은 OFF3회다. 동일20000회 정수 계산으로 ON/OFF를 비교했다.
- tR0은 경로 오버헤드 진단이다. CMM-H0에서는 기존 disable 명령이program/erase도0으로 바꾸지만 진단 구간에 새 mapping/program은 없음을 확인했다. 경로 오버헤드를 단순 차감해 순수 NAND 비용으로 해석하지 않는다.
- CMM-H40의 전체 L곡선 일부는 선행 완료 코호트의 동일 binary·설정을 재사용했다. 대표점·진단·20/80은 후속 코호트에서 새로 측정했다. 각 CSV행의 origin/cohort가 출처를 구분한다. Recall 튜닝에 사용한 쿼리가 최종10000query에 포함되는 한계가 있다.

## 그림과 데이터

PDF: Figure1 Recall–Latency, Figure2 Page/Beam, Figure3 Pipeline, Figure4 phase, Figure5 main/helper tail, Figure6 실제 지연 민감도와 별도 가정 모델, Figure7 플랫폼 검증. `aggregate.csv`, `comparisons.csv`, `mapping-concurrency.csv`, `trace-overhead.csv`, `micro-summary.csv`, `diagnostics.json`을 함께 보존했다.

Figure6의 보조 모델은 `serial=S+R+C`, `partial=S+M+max(C,R−M)`의 가정 예시이며 하드웨어 예측이나 측정값 fit이 아니다. Application clock과 QEMU model clock을 서로 정렬하거나 차감하지 않았다. 파일 페이지→LPN→LUN은 filesystem extent/PFN과 실제 서비스 trace로 연결했으며, 매핑 누락 beam은 collision 통계에서 제외하고 coverage를 별도로 적었다.

원자료: `/home/ohdh95/graduate_work/results/raw/ISPASS-07-PageSearch/femu-af-20261128-a1`. 분석: `/home/ohdh95/graduate_work/results/processed/ISPASS-07-PageSearch/femu-af-20261128-a1`. 실행 자동화: `scripts/run-page-femu-experiment.py`, 설정: `configs/page-femu-af-20261128-a1.json`.

이 실험은 같은 NAND 설정을 둔 에뮬레이션 경로의 비교다. 실제 상용 SSD/CMM-H의 성능 순위, CXL 링크 대역폭, 하드웨어 OoO/MLP를 재현했다고 주장하지 않는다. full-helper/device-prefetch 변경과 추가W·sigma·레이아웃 sweeps는 이번 범위 밖이다.
