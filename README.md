# Cylon V1.1 — source snapshot

이 브랜치는 CMM-H 기반 ANNS 실험용 Cylon V1.1의 **소스·패치·빌드 설정**을 보관한다.
기존 `main`과 별도의 소스 스냅샷이며 공개 Cylon의 전체 Git 이력을 복제한 브랜치는 아니다.

| 디렉터리 | 원본 커밋 | 의미 |
|---|---|---|
| `base-86971950` | `86971950f7bc14b93652afbe0f3b703245aa7033` | 기본 V1.1 |
| `query-nand-51d260f6` | `51d260f611f6a80d8d2ad1ae4a6e3444fe9f907e` | 쿼리별 NAND 계측 확장판 |

공개 기반 커밋은 `4c5e196c09676db18114f4d09509b290c7385978`이다.
V1.1은 모델에 발행된 NAND 읽기 카운터와 호스트 snapshot/reset, Next-N admission 구분, 실행별 로그 위치를 추가했다.
`query-nand`에는 추가 MMIO 계측 인터페이스가 있다. V2 helper-support pending-fill 기능은 이 버전의 기능이 아니다.
NAND 카운터는 응용 페이지 참조 수나 CPU 캐시를 포함한 전체 접근 수가 아니다.

## 포함 항목

- 각 디렉터리의 `source/CylonFEMU/`: 해당 버전의 소스, 라이선스, 펌웨어와 build subproject 소스.
- `changes-from-upstream.patch`: 공개 기반 대비 변경 전체.
- `query-nand-extension.patch`: 기본판에서 계측판으로의 변경.
- `build-records/`: 보존된 configure/의존성/바이너리 버전 기록. 과거 빌드 서버의 절대 경로가 포함될 수 있다.
- `PROVENANCE.json`: 원본 버전, 의존성 commit 및 로컬 보관 위치.

QEMU 실행 바이너리는 GitHub에 포함하지 않았다. 기록에 나오는 바이너리는 서버 `/home/ohdh95/final_work/Cylon_V1.1`에 보존되어 있다.
기본판 `build-v11-reused`에는 원래 configure 로그가 없었다. 따라서 기본판 빌드 옵션까지 완전히 확인되었다고 주장하지 않는다.

## 계측판 재빌드

기존 빌드 환경은 Ubuntu 22.04 / GCC 11.4 계열이다. 시스템 개발 의존성은 `query-nand-51d260f6/build-records/meson-info/intro-dependencies.json`을 참고한다.

```bash
git clone --single-branch --branch Cylon_V1.1 https://github.com/ohdh95/cmm_h_ANNS.git
cd cmm_h_ANNS/query-nand-51d260f6/source/CylonFEMU
mkdir build-reproduce
cd build-reproduce
../configure --target-list=x86_64-softmmu --enable-kvm --enable-slirp --disable-download
ninja -j16 qemu-system-x86_64
./qemu-system-x86_64 --version
```

빌드 subproject는 wrap revision이 일치하는 소스를 함께 보관했다. 시스템 공유 라이브러리는 포함하지 않았다.
향후 VM 실행 시 `-L`에 해당 소스의 `pc-bios` 절대 경로를 지정하고 실험별 메모리·NUMA·장치 설정을 사용한다.
호스트 커널은 [Cylon_kernel 브랜치](https://github.com/ohdh95/cmm_h_ANNS/tree/Cylon_kernel)를 참고한다.
Guest 커널, VM OS 이미지, 데이터, 인덱스와 DiskANN은 이 브랜치에 포함하지 않는다.
이번 게시 작업에서는 재빌드·부팅·실험을 수행하지 않았다.
