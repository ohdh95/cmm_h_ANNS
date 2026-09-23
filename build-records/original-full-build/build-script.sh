#!/usr/bin/env bash
# User-space build/staging only. No sudo, install, GRUB mutation or VM control.
set -euo pipefail
kernel_src=/home/ohdh95/graduate_work/Cylon/worktrees/dualslot-lifetime-fix/CylonLinux
kernel_out=/home/ohdh95/graduate_work/.build/cylon-dualslot-lifetime-fix
kernel_release=6.4.6-cylon-dualslot-fix
build_record=/home/ohdh95/graduate_work/results/raw/KERNEL-Dualslot-Lifetime/full-build-0911-a1
install_stage=/home/ohdh95/graduate_work/results/scratch/KERNEL-Dualslot-Lifetime/install-0911-a1
workspace_root=/home/ohdh95/graduate_work

[[ -n ${TMUX:-} ]] || { echo 'Run in tmux'; exit 1; }
[[ ! -e "$build_record" && ! -e "$install_stage" ]] || {
    echo 'Fresh record/staging paths required'; exit 1;
}
[[ $(git -C "$kernel_src" branch --show-current) == experiment/dualslot-lifetime-fix ]]
[[ $(git -C "$kernel_src" rev-parse HEAD) == 4c5e196c09676db18114f4d09509b290c7385978 ]]
[[ $(<"$kernel_out/include/config/kernel.release") == "$kernel_release" ]]
mkdir -p "$build_record" "$install_stage"
exec > >(tee "$build_record/build.log") 2>&1
trap 'rc=$?; printf "FULL_BUILD_EXIT=%s\n" "$rc"; date --iso-8601=seconds' EXIT
date --iso-8601=seconds
printf 'SOURCE=%s\nOUTPUT=%s\nSTAGING=%s\n' "$kernel_src" "$kernel_out" "$install_stage"
uname -r
cp --no-clobber "$0" "$build_record/build-script.sh"
git -C "${kernel_src%/CylonLinux}" diff --no-ext-diff -- CylonLinux > "$build_record/kernel.patch"
cmp "$build_record/kernel.patch" "$workspace_root/results/raw/KERNEL-Dualslot-Lifetime/build-0911-a1/kernel-postbuild.patch"
cp --no-clobber "$kernel_out/.config" "$build_record/kernel.config"
python3 -B "$workspace_root/scripts/test_cylon_dualslot_lifetime.py"
make -C "$kernel_src" O="$kernel_out" CC=gcc-11 -j16 bzImage modules
[[ $(<"$kernel_out/include/config/kernel.release") == "$kernel_release" ]]
test -s "$kernel_out/arch/x86/boot/bzImage"
test -s "$kernel_out/System.map"
test -s "$kernel_out/Module.symvers"
make -C "$kernel_src" O="$kernel_out" CC=gcc-11 \
    INSTALL_MOD_PATH="$install_stage" INSTALL_MOD_STRIP=1 DEPMOD=/bin/true modules_install
mkdir "$install_stage/boot"
install -m 0644 "$kernel_out/arch/x86/boot/bzImage" "$install_stage/boot/vmlinuz-$kernel_release"
install -m 0644 "$kernel_out/System.map" "$install_stage/boot/System.map-$kernel_release"
install -m 0644 "$kernel_out/.config" "$install_stage/boot/config-$kernel_release"
test -s "$install_stage/lib/modules/$kernel_release/kernel/arch/x86/kvm/kvm-intel.ko"
modinfo -F vermagic "$install_stage/lib/modules/$kernel_release/kernel/arch/x86/kvm/kvm-intel.ko"
[[ $(modinfo -F vermagic "$install_stage/lib/modules/$kernel_release/kernel/arch/x86/kvm/kvm-intel.ko") == "$kernel_release "* ]]
git -C "${kernel_src%/CylonLinux}" diff --no-ext-diff -- CylonLinux > "$build_record/kernel-after.patch"
cmp "$build_record/kernel.patch" "$build_record/kernel-after.patch"
cmp "$build_record/kernel.config" "$kernel_out/.config"
printf 'FULL_KERNEL_AND_MODULES_STAGED=PASS\n'
printf 'Nothing installed; host kernel and VM unchanged.\n'
