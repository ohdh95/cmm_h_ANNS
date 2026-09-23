# Cylon host kernel — source snapshot

실험에 사용한 호스트 커널 **`6.4.6-cylon-dualslot-fix`**의 소스·패치·빌드 설정을 보관한다.
Guest Linux 6.4.6과는 다른 커널이다. 기존 `main`과 별도의 소스 스냅샷이며 전체 upstream Git 이력은 포함하지 않는다.

## 버전과 변경

- 공개 기반: Cylon `4c5e196c09676db18114f4d09509b290c7385978`의 `CylonLinux`.
- 실제 변경: 기존 `dualslot-lifetime-fix` 작업 트리의 미커밋 수정. `patches/dualslot-lifetime-fix.patch`로 보존했다.
- `source/CylonLinux`: 위 패치가 **이미 적용된 소스**. 다시 적용하지 않는다.
- `source/CylonLinux/.config`: 실제 커널 빌드 설정.
- `build-records/`: 원래 빌드 명령·로그·설정·Module.symvers와 부팅 기록. 과거 서버 절대 경로와 당시 상태를 포함한다.
- `PROVENANCE.json`: 출처와 보관/제외 범위.

수정 파일은 다음 네 개다.

- `arch/x86/kvm/mmu/mmu.c`
- `arch/x86/kvm/mmu/tdp_mmu.c`
- `include/linux/kvm_ext.h`
- `virt/kvm/kvm_main.c`

원래 빌드 기록의 `installed: false`는 **빌드 직후** 상태이며, 뒤의 설치·부팅 기록과 구분한다.
서버 `/home/ohdh95/final_work/Cylon_kernel`에는 실제 부팅 이미지·설치 모듈도 보존되어 있으나, GitHub에는 올리지 않았다.
개인 서명 키, Guest 커널, VM 이미지, 데이터·인덱스도 포함하지 않았다.

## 빌드 예시 — 설치는 별도

GCC 11.4 계열을 사용했다. 아래는 새 clone에서 실행하는 빌드 예시다. 소스에 설정이 들어 있으므로 설정을 보관하고 깨끗한 상태에서 복원한다.

```bash
git clone --single-branch --branch Cylon_kernel https://github.com/ohdh95/cmm_h_ANNS.git
cd cmm_h_ANNS/source/CylonLinux
cp .config ../host-cylon.config
make mrproper
cp ../host-cylon.config .config
make CC=gcc-11 olddefconfig
make CC=gcc-11 -j16 bzImage modules
```

실제 과거 명령은 `build-records/original-full-build/build-script.sh`를 참고하되 서버 절대 경로를 수정하지 않고 그대로 실행하지 않는다.
커널 서명 키는 제공하지 않는다. 재빌드한 모듈의 서명/Secure Boot 정책은 대상 호스트에서 별도로 확인한다.
기록의 `memmap`/NUMA 배치는 기존 서버 전용이다. 다른 장비에서 그대로 사용하면 안 된다.
이번 게시 작업에서는 재빌드·설치·GRUB 변경·재부팅하지 않았다.

장치 에뮬레이터 소스는 [Cylon_V1.1](https://github.com/ohdh95/cmm_h_ANNS/tree/Cylon_V1.1) 및 [Cylon_V2](https://github.com/ohdh95/cmm_h_ANNS/tree/Cylon_V2) 브랜치에 있다.
