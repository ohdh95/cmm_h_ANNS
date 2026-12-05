# Cylon+ IV-C~IV-E 재측정

BIGANN360M의 DiskANN, Starling, MARGO가 같은 노드 레코드와 PQ 데이터를 사용하는지 확인한 뒤 측정한다. 레이아웃은 완전한 매핑 검사와 레코드 바이트 대조를 통과해야 한다. DEEP180M 레이아웃 생성은 별도 작업이다.

## 실행 조건

| 항목 | 설정 |
| --- | --- |
| 검색 | DiskANN beam search, W=4, K=10, T=1 |
| 장치 | IV-B의 Cylon+ V2 VM, 96 GiB CMM-H, 4,915 MiB 16-way FIFO, NAND 읽기 40 µs |
| 비활성화 | helper, CPU prefetch, Next-N, 소프트웨어 node cache, 검색 warmup |
| 시간 | Guest CLOCK_MONOTONIC_RAW per-query ns |
| 데이터 배치 | 검색 그래프는 CMM-H, PQ와 쿼리는 일반 DRAM |

## 코드와 실행기

`DiskANN_CMMH`의 `913eba84` 소스에서 `bigann-sync`와 `page-trace`를 시스템 RAM 백엔드로 빌드한다. `run_experiment.py`에 IV-B 스크립트 경로, 검증된 런타임, guest 디렉터리에 읽기 전용 마운트한 입력 공유 경로와 측정할 바이너리를 전달한다. `prepare_inputs.py`는 쿼리와 GT를 동일한 순서로 재배열하고 ID 배열과 SHA-256을 보존한다. `run_experiment.py`는 검증된 SSH 및 QMP 경로로 READY/GO/ACK를 제어한다. 단계별 장치 증거와 원시 자료는 실행별 디렉터리에 남는다.

- IV-C는 원본 쿼리 순서 10,000개를 사용한다. L=300을 먼저 확인하고 나머지 일곱 L은 레이아웃마다 한 번 적재한 상태에서 실행한다. 각 L 직전 장치 캐시와 EPT를 초기화한다.
- IV-D는 별도 앱으로 세 트레이스를 수집하고 같은 L=300 실행의 결과와 비교한다. 논리 페이지에서 전체 연관 FIFO/LRU와 페이지 번호 modulo 기반 16-way 모델을 각각 계산한다.
- IV-E는 레이아웃 하나를 적재한 채 5개 순열의 timing/counter 패스를 교대로 실행한다. timing은 원시 쿼리 지연을 200개씩 집계한다. counter 패스는 200개마다 카운터만 읽고 캐시를 유지한다. 두 패스 사이에는 cold cache를 적용하고 검색 결과와 NAND 총량을 비교한다. 순열은 새로 생성한 seed 42–46을 사용한다.
- 모든 정상 실행은 초반과 마감의 CMM-H PFN 표본을 비교한다. 측정 구간마다 bypass, unmapped allocation, write, prefetch 및 pending demand 카운터를 확인한다.

`aggregate.py`는 원본 입력 순서와 비교 결과를 확인하고 CSV, 그림 PDF 5개, 논문용 비교표를 만든다. 장치 카운터와 트레이스 시뮬레이션의 미스율은 별개다. `deep_inputs.py`는 공식 DEEP1B 파일의 헤더를 조회한 뒤 필요한 바이트 구간을 예약해 이어 받는다.

## 재현 기록

호스트는 Xeon Gold 6426Y이고 검색 작업은 guest vCPU 0에 고정한다. 원래 논문에 기록된 호스트는 Xeon Gold 6442Y다. 측정의 실제 QEMU SHA-256, CPU 배치, 지속적인 backing 검증과 layout hash는 각 결과 디렉터리에 남는다.

적재 후 FTL은 VM에 남는다. 현재 장치 카운터의 쓰기와 unmapped allocation은 검사할 수 있으며, GC 동작을 직접 세는 카운터는 이 VM에서 제공되지 않는다.

## 측정 결과

- [2026-12-05 BIGANN360M 결과](results/2026-12-05-bigann360m/README.md)
## DEEP180M IV-C

DEEP1B의 첫 1억 8천만 개 벡터로 생성한 DiskANN·Starling·MARGO 레이아웃을 사용한다. 입력은 96차원 float32, 레코드는 512바이트, 페이지당 레코드는 8개다. 기본 그래프, PQ와 이 부분집합의 GT를 세 레이아웃이 공유한다.

`deep-sync`를 시스템 RAM 백엔드로 빌드한다. `run_experiment.py --dataset deep180m --section ivc --retained-smoke --levels 300 50 100 150 200 250 350 400`으로 실행하면 레이아웃마다 인덱스와 PQ를 한 번 적재한다. 첫 패스는 원래 순서의 첫 120개 쿼리를 검사한다. 본 측정의 각 L은 장치 캐시·EPT를 초기화하고 전체 쿼리 1만 개를 연속 실행한다.

- [2026-12-05 DEEP180M IV-C 결과](results/2026-12-05-deep180m/README.md)
