# Cylon V2 — source snapshot

이 브랜치는 CMM-H 기반 ANNS의 helper/Next-N 실험용 Cylon 소스·패치·빌드 설정을 보관한다.
기존 `main`과 별도의 소스 스냅샷이며 공개 Cylon의 전체 Git 이력을 복제한 브랜치는 아니다.

| 디렉터리 | 원본 커밋 | 의미 |
|---|---|---|
| `baseline-42c97688` | `42c976883d407c11bc2c7aef881d9739d1e1c85c` | V2.0 demand-pending-fill 기준판 |
| `nextn-4f6fbc42` | `4f6fbc42e829e19ee18e87f686f6b2e36171a321` | 실제 helper/Next-N 실험 통합판 |

**기준 V2.0은 nonzero legacy Next-N을 거부한다.** Next-N 실험에는 `nextn-4f6fbc42`를 사용한다.
기준판과 통합판을 같은 코드라고 해석하지 않는다.

V2 계열은 독립적인 pending fill과 동일 페이지 요청의 join 등 helper가 발생시키는 실제 load 요청의 중첩을 위한 장치 측 처리를 포함한다.
FTL 소비자 스레드를 여러 개로 만든 버전은 아니다. helper worker 자체는 DiskANN 응용 코드이며 이 브랜치에 DiskANN을 포함하지 않는다.
통합판은 Next-N, 카운터 drain/reset 처리가 추가되어 있고 synchronous single-GFN TLB flush를 사용한다.
V1.1 query-MMIO 계측 인터페이스와 동일한 버전은 아니다.

## 포함 항목

- 각 버전의 `source/CylonFEMU/`: 소스, 라이선스, 펌웨어와 build subproject 소스.
- 각 버전의 `changes-from-upstream.patch`: 공개 Cylon `4c5e196c09676db18114f4d09509b290c7385978` 대비 변경.
- `nextn-integration.patch`: V2.0 기준판 → 실험 통합판 차이.
- `nextn-4f6fbc42/build-records/`: 원래 configure/의존성/버전과 build-state 기록.
- `PROVENANCE.json`: 출처와 버전. 기록의 로컬 절대 경로는 과거 빌드 서버 기준이다.

QEMU 실행 바이너리는 업로드하지 않았다. 통합판 실제 바이너리는 서버 `/home/ohdh95/final_work/Cylon_V2`에 보존되어 있다.

## 통합판 재빌드

기존 환경은 Ubuntu 22.04 / GCC 11.4.0 / Ninja 1.10.1이다. 시스템 개발 의존성은 `build-records/meson-info/intro-dependencies.json`을 참고한다.

```bash
git clone --single-branch --branch Cylon_V2 https://github.com/ohdh95/cmm_h_ANNS.git
cd cmm_h_ANNS/nextn-4f6fbc42/source/CylonFEMU
mkdir build-reproduce
cd build-reproduce
../configure --target-list=x86_64-softmmu --enable-kvm --enable-slirp --disable-download
ninja -j16 qemu-system-x86_64 tests/unit/test-femu-cxl-pending-fill tests/unit/test-femu-cxl-request-lifetime
./tests/unit/test-femu-cxl-pending-fill
./tests/unit/test-femu-cxl-request-lifetime
python3 -B ../tests/unit/test-femu-spte-coherence.py
```

빌드 subproject는 wrap revision과 일치하는 소스를 보관했다. 시스템 공유 라이브러리는 포함하지 않는다.
실행 시 `-L`에는 해당 소스의 `pc-bios` 절대 경로를 지정한다.
호스트 커널은 [Cylon_kernel 브랜치](https://github.com/ohdh95/cmm_h_ANNS/tree/Cylon_kernel)를 참고한다.
Guest 커널, VM 이미지, 데이터·인덱스와 DiskANN은 이 브랜치에 포함하지 않는다.
이번 게시 작업에서는 재빌드·부팅·실험을 수행하지 않았다.

## IV-B read-overlap benchmark

[Build, measurement, and result verification](ivb_microbench/README.md).
