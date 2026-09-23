# CMM-H DiskANN search

CMM-H를 guest system RAM으로 사용하는 DiskANN 검색 코드의 실험별 소스 보관본이다.
사용자가 수정한 CMM-H 직접 접근 코드를 기반으로 실험용 layout mapping, 측정 구간 제어, helper/계측 기능을 추가한 버전들을 구분해서 보관했다.
새로 알고리즘을 통합하거나 기존 실험 코드를 변경하지 않았다.

## 사용할 버전

| 디렉터리 (`variants/` 아래) | 실험/용도 | 원본 버전 |
|---|---|---|
| `bigann-sync` | BIGANN360M 기본 DiskANN/Starling/MARGO layout 비교. T1, helper OFF | `a0cfa9c26aba6434e25b4c05105159e93ac67655` + per-L gate 수정 |
| `deep-sync` | DEEP180M 동기 layout 비교. 512 B record, 8 records/page | 동일 commit + DEEP geometry/per-L gate 수정 |
| `helper` | helper ON/OFF, W=1/2/4/8, Next-N 실험의 검색 응용 | `a0cfa9c26aba6434e25b4c05105159e93ac67655` |
| `beam-sweep` | Cylon V1.1에서 W별 순차 검색 측정 | `afd4879fdd5ff84db3c3fa5dac54577171adfba3` |
| `query-nand` | cache warming/capacity의 쿼리별 latency·NAND 계측 | `b8cee82063ea5a327401c5ce4beffb57789df217` |
| `page-trace` | BIGANN 세 layout의 논리적 페이지 참조 trace | 위 `b8cee820…` + trace 수정 |
| `margo-page-count` | BIGANN/DEEP MARGO 페이지 접근 횟수 조사 | `a0cfa9c…` + trace/geometry 수정 |

일반 BIGANN 검색 코드를 보려면 **`variants/bigann-sync/source`**, helper 구현은 **`variants/helper/source`**부터 보면 된다.
각 `source/`는 독립적인 빌드 소스이며, `changes-from-commit.patch`는 **이미 적용**되어 있다. 재적용하지 않는다.
미커밋 C++/헤더 변경과 관련 untracked 헤더·테스트도 보존했다. 정확한 원본 경로와 패치 대조 범위는 `SOURCE.json`/`PROVENANCE.json`을 참고한다.

## 핵심 코드 위치

각 `variants/<version>/source/`를 기준으로 한다.

| 파일 | 역할 |
|---|---|
| `apps/search_disk_index.cpp` | 검색 CLI, layout/쿼리 설정, 측정 구간 제어 |
| `src/pq_flash_index.cpp` | `DISKANN_CMMH_SYSTEM_RAM` 분기: CMM-H 레코드 직접 접근과 graph search |
| `src/cmmh_index_backing.cpp` | `numa_alloc_onnode`, 인덱스 적재, 재사용할 backing 관리 |
| `src/fixed_record_layout_map.cpp` | logical node → relayout된 레코드 위치 변환 |
| `include/flash_index_runtime_config.h` | CMM-H 검색 runtime 설정 |
| `src/cmmh_cell_protocol.cpp` | READY/GO/ACK, per-L 측정 경계 |
| helper판의 `src/cmmh_helper_load_prefetcher.cpp` | helper 작업 큐와 worker의 실제 1-byte load |
| query-nand판의 `include/cmmh_query_nand.h` | Cylon query-NAND MMIO 계측 |
| trace판의 `include/page_reference_trace.h` | T1 논리적 노드 소비 시점의 페이지 참조 기록 |

helper는 CPU `PREFETCHT0` 명령과 다르다. worker가 페이지 첫 바이트를 실제로 load한다.
page trace는 CPU cache/CXL transaction trace가 아니다. 계측을 켠 trace pass의 시간을 일반 성능 결과로 사용하지 않는다.

## 빌드

기존 빌드 환경은 Linux x86-64 / GCC 11 계열 / CMake 3.22 계열이다.
Boost program_options, Intel MKL/OpenMP, libaio, libnuma, tcmalloc 개발 라이브러리가 필요하다.
실제 라이브러리 경로·빌드 옵션은 각 `build-records/CMakeCache.txt`, link/flags 기록을 참고한다. 과거 서버 절대 경로를 그대로 새 장비에 적용하지 않는다.

```bash
git clone --single-branch --branch DiskANN_CMMH https://github.com/ohdh95/cmm_h_ANNS.git
cd cmm_h_ANNS
cmake -S variants/bigann-sync/source -B build-reproduce/bigann-sync \
  -DCMAKE_BUILD_TYPE=Release -DDISKANN_CMMH_SYSTEM_RAM=ON
cmake --build build-reproduce/bigann-sync --target search_disk_index -j8
build-reproduce/bigann-sync/apps/search_disk_index --help
```

DEEP/helper 등은 위의 source/output 경로를 해당 variant로 바꿔 별도로 빌드한다.
MKL/Boost 자동 탐색이 실패하면 설치 환경과 원래 CMake 기록을 확인해야 한다.
기존 guest ABI에 맞춰 링크할 때 사용한 `DISKANN_CMMH_RUNTIME_LIBSTDCXX` 경로도 기록했다. 재현 guest의 실제 libstdc++ 경로를 지정해야 하며 이 옵션이 시스템 의존성 전체를 대체하는 것은 아니다.

원래 Git의 `gperftools` gitlink는 `fe85bbdf4cb891a67a8e2109c1c22a33aa958c7e`이다. 실험 소스에는 submodule checkout이 없었고 Linux의 설치된 tcmalloc 개발 라이브러리를 사용했다. 이 export에 별도 submodule 소스를 추가하거나 Windows 빌드를 검증하지 않았다.

**버전 기록 주의:** 이 저장소는 소스 스냅샷이다. 재빌드 시 프로그램의 `DISKANN_BUILD_PROVENANCE`에는 이 게시 저장소의 commit 또는 `unknown`이 들어갈 수 있다. 옛 실행기의 원본 commit 하드코딩 검사와 그대로 일치하지 않을 수 있으므로 원본 commit + patch는 `SOURCE.json`을 기준으로 대조한다. 검사를 무조건 우회하는 코드는 추가하지 않았다.

## 실행 조건과 측정 경계

- `--storage_backend cmmh`, `--cmmh_numa_node`에는 **guest에서 확인한 CMM-H NUMA node**를 지정한다. host node 번호와 혼동하지 않는다.
- `--cmmh_allocation_bytes`는 적재할 disk index 파일 크기에 맞춘다. 기존 BIGANN360M/DEEP180M formal payload는 92,160,004,096 B였다.
- index prefix(PQ 등), disk index 파일, layout map, query, ground truth가 별도로 필요하다. layout 이름만 바꿔서는 relayout되지 않는다.
- 일반 동기 비교는 T1, `--cmmh_cpu_prefetch false`, helper OFF다. helper판의 OFF 설정은 `false/0/0/0`(load/workers/queue/lookahead)이다.
- helper ON 예: `--cmmh_helper_load true --cmmh_helper_workers 4 --cmmh_helper_queue_depth 32 --cmmh_helper_lookahead 4`. worker와 W의 관계는 해당 실험 설정을 따른다.
- `--cmmh_wait_for_go`를 사용하면 stdin 제어를 기다린다. 적재 완료 후 GO, 각 L의 GO_L/ACK_L 등은 실행기가 보내며 **호스트 Cylon cache clear/counter reset과 연동**한다. 검색 프로그램만 실행했다고 자동으로 동일한 cold 조건이 만들어지는 것은 아니다.
- NAND 계측은 [Cylon_V1.1](https://github.com/ohdh95/cmm_h_ANNS/tree/Cylon_V1.1)의 query-nand 확장판과 명시적인 PCI resource 경로가 필요하다. NAND 발행 수를 전체 메모리 접근 수로 나누어 장치 hit rate라고 해석하지 않는다.
- helper/Next-N 실험은 [Cylon_V2](https://github.com/ohdh95/cmm_h_ANNS/tree/Cylon_V2)의 해당 통합판과 구분해서 사용한다. device Next-N은 DiskANN 옵션만으로 구현되는 기능이 아니다.

## 보관 범위

소스·패치·빌드 설정·라이선스와 출처를 GitHub에 게시한다. 서버 `/home/ohdh95/final_work/DiskANN_CMMH`에는 각 버전의 기존 `bin/search_disk_index`도 보존하지만 **바이너리는 GitHub에서 제외**한다.
데이터셋, 인덱스, VM 이미지, 개인 키와 Slack 자격증명은 포함하지 않는다. 원래 tracked `perf.data`, `AnyBuildLogs`, Rust test data도 제외했다.
실험 자동 실행기·VM launcher·입력 데이터까지 모은 전체 reproduction 패키지는 아직 아니다.
이번 작업은 복사/게시만 수행했으며 원본 수정, 재빌드, 실험 재실행, 대용량 해시 검증은 하지 않았다.
