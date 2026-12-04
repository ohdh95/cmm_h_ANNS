# IV-B Cylon+ NAND 읽기 중첩 마이크로벤치마크

동일한 Cylon+ VM에서 네 워커가 각각 다른 채널과 LUN의 4 KiB 페이지를 한 번씩 읽는다. `seq`는 선행 읽기의 완료 후 다음 워커에 토큰을 전달한다. `par`는 시작 신호를 받은 네 워커가 독립적으로 발행한다. 제어 스레드는 별도 vCPU를 사용한다. 4,096배치를 다섯 쌍으로 실행하며 홀수 쌍은 `seq → par`, 짝수 쌍은 `par → seq`로 측정한다.

## 빌드와 실행

```bash
cmake -S ivb_microbench -B build/ivb -DCMAKE_BUILD_TYPE=Release
cmake --build build/ivb -j

ivb_microbench/scripts/check_env.sh --runtime "$CYLON_RUNTIME" --output "$OUT/preflight"
ivb_microbench/scripts/run_overlap.sh --runtime "$CYLON_RUNTIME" \
  --binary build/ivb/read_overlap --output "$OUT/measurement" \
  --source-revision "$(git rev-parse HEAD)" --worker-cpus 0,1,2,3 --controller-cpu 4
```

런타임은 `launch.json`, `guest.json`, `pinning.json`, `control.lock`을 사용하는 portable Cylon V2 형식이다. 실행기는 기존 attestation의 QEMU PID, 바이너리 SHA‑256, QMP peer, SSH host key, vCPU/FTL/poller affinity와 실제 장치 속성을 확인한다. 기존 guest `iva-guest-memory.py`로 잠긴 gate에서 CMM-H 실제 NUMA 배치와 PFN 표본을 확인한다. 이름과 권한을 검사한 기존 CXL label mailbox로 캐시·EPT 초기화와 drained counter window를 제어한다.

게스트는 128 MiB 후보 영역을 CPU가 없는 CMM-H NUMA 노드에 할당하고 각 4 KiB 페이지의 첫 8바이트에 고유한 nonzero 값을 기록한다. 프로세스 단위 THP 비활성화와 실제 base page 배치를 확인한다. 제어 데이터와 worker 결과는 일반 DRAM에 둔다. 측정 사이 같은 할당을 유지한다. `mlock` 사용 가능 여부는 게스트 기록에 남기며, 측정마다 독립 PFN 표본과 모든 읽기의 LPN 및 실측 PPA를 검증한다.

## Cylon+ 계측판

기반은 `Cylon_V2`의 `53ab65e` 스냅샷이다. 아래 두 패치를 순서대로 적용한다. 첫 패치는 선행 IV-A에 실제 사용한 attested V2 계측 및 실행 변경을 복원한다. 둘째 패치는 FTL이 실제 서비스 시각을 예약할 때 조회한 PPA를 같은 trace 이벤트에 보존한다.

```bash
BENCH=$(realpath ivb_microbench)
FEMU=$(realpath nextn-4f6fbc42/source/CylonFEMU)
patch -d "$FEMU" -p1 < "$BENCH/patches/attested-cylon-v2.patch"
patch -d "$FEMU" -p1 < "$BENCH/patches/full-ppa-trace.patch"
mkdir build-cylon-ivb
cd build-cylon-ivb
"$FEMU/configure" --target-list=x86_64-softmmu --enable-kvm --enable-slirp --disable-download
ninja qemu-system-x86_64 tests/unit/test-femu-cxl-pending-fill tests/unit/test-femu-cxl-request-lifetime
```

`ispass-events-v2`의 `nand_service_start` 및 `nand_completed` 레코드에서 `model_start_ns`, `model_end_ns`는 QEMU real-time 모델의 LUN 예약 구간이다. `page_id`는 CXL 장치의 LPN이다. `aux`의 최상위 비트는 완전한 FTL PPA를 표시하고, 나머지 비트는 해당 예약 시점의 FEMU `struct ppa` 값이다. 서비스 구간과 PPA는 FTL 조회 결과를 사용한다. 모델 스케줄러의 NAND 지연값과 LUN 가용 시각 계산을 그대로 사용한다.

매니페스트는 일반 DRAM 제어 스레드의 순서가 고정된 실제 냉각 후 읽기를 NAND issue 순서와 대조해 구성한다. 전체 후보의 LPN은 고유하며 guest PFN 표본과 CXL GPA 시작 주소를 사용해 변환을 독립 검증한다. 각 배치에는 실제 PPA의 서로 다른 채널을 선택한다. 본 측정마다 원래 LPN·채널·LUN·plane·block·page와 실측 기록을 대조한다. 채널/LUN만 제공하는 기존 계측판은 `--diagnostic-only`로 확인할 수 있으며, 출력 상태는 `DIAGNOSTIC_COMPLETE`로 구분한다.

## 산출물 및 검증

- `page_manifest.csv`와 `raw/<run_id>/`에 장치 설정, 캐시·EPT 초기화 기록, NAND window, 게스트 워커 시각 및 원본 NAND 트레이스를 보존한다.
- 4배치 초기 검사와 128배치 스모크는 값, PPA, thread affinity와 NAND 발행 수를 교차 검증한다. trace off 스모크와 일반 DRAM 제어 비용도 별도로 기록한다. 본 측정 두 모드에서 trace 상태를 동일하게 사용한다.
- `processed/summary.csv`에 5회 평균과 표준편차, pooled 분위수, 평균·pooled 중첩도, NAND 수, 발행 skew, 제어 비용과 지연 감소율을 저장한다. `pairs.csv`는 쌍별 중첩도와 지연 감소율을 제공한다.
- 기존 플랫폼 수치와 별도로 분석한다. Guest 배치 지연은 시작 신호에서 마지막 읽기 완료까지이고, 모델 중첩도는 NAND 서비스 구간 길이 합을 합집합 길이로 나눈 값이다. 호스트 모델 시간과 게스트 타이머의 차분을 사용하지 않는다.

장치 제어 및 인증된 SSH/QMP 어댑터는 앞선 IV-A portable controller의 mailbox·trace 검증을 사용한다.

## 측정 결과

- [2026-12-04 채널·LUN 진단](results/2026-12-04-diagnostic/README.md)

- [2026-12-04 전체 PPA 검증](results/2026-12-04-full-ppa/README.md)
