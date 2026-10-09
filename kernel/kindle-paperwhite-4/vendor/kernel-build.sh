#!/usr/bin/env bash
set -Eeuo pipefail
umask 022

usage() {
  cat <<'EOF'
Usage: kernel-build.sh --source DIR --config FILE --host-tools DIR --lzo-tools DIR --output DIR

All input paths must be explicit. OUTPUT must not already exist. See manifest.json
for pinned hashes, image, targets, and environment. This runner is a host build
candidate; it does not create a signed update package or validate bootability.
EOF
}

fail() { printf 'PREFLIGHT_REJECTED reason=%s\n' "$1" >&2; exit 2; }
sha_file() { sha256sum -- "$1" | awk '{print $1}'; }

tree_hash() {
  local root=$1 p rel kind value record digest
  local tmpdir hfile paths_file filelist
  local -A file_hashes=()
  tmpdir=$(mktemp -d "$hash_tmp_root/.pw4-tree-hash.XXXXXX")
  tree_tmp_dirs+=("$tmpdir")
  hfile=$tmpdir/hash-input; paths_file=$tmpdir/all-paths; filelist=$tmpdir/file-paths
  LC_ALL=C find "$root" -mindepth 1 -print0 | LC_ALL=C sort -z >"$paths_file"
  LC_ALL=C find "$root" -type f -print0 | LC_ALL=C sort -z >"$filelist"
  while IFS= read -r -d '' record; do
    [[ $record =~ ^([0-9a-f]{64})\ \ (.*)$ ]] || return 1
    digest=${BASH_REMATCH[1]}; p=${BASH_REMATCH[2]}
    file_hashes["$p"]=$digest
  done < <(xargs -0 sha256sum --zero <"$filelist")
  while IFS= read -r -d '' p; do
    rel=${p#"$root"/}
    if [[ -L $p ]]; then
      kind=L; value=$(readlink -- "$p")
    elif [[ -d $p ]]; then
      kind=D; value=
    else
      kind=F; value=${file_hashes[$p]}
    fi
    printf '%s\0%s\0%s\n' "$rel" "$kind" "$value" >>"$hfile"
  done <"$paths_file"
  sha_file "$hfile"
  unlink "$hfile"; unlink "$paths_file"; unlink "$filelist"; rmdir "$tmpdir"
}

cleanup_tree_temps() {
  local dir
  for dir in "${tree_tmp_dirs[@]}"; do
    if [[ -d $dir ]]; then
      [[ ! -e $dir/hash-input ]] || unlink "$dir/hash-input"
      [[ ! -e $dir/all-paths ]] || unlink "$dir/all-paths"
      [[ ! -e $dir/file-paths ]] || unlink "$dir/file-paths"
      rmdir "$dir" 2>/dev/null || true
    fi
  done
}

tree_tmp_dirs=()
trap cleanup_tree_temps EXIT

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
source_dir= config_file= host_tools= lzo_tools= output_dir=
modules_c=() modules_d=()
while (($#)); do
  case $1 in
    --source) (($# >= 2)) || { usage >&2; exit 2; }; source_dir=$2; shift 2 ;;
    --config) (($# >= 2)) || { usage >&2; exit 2; }; config_file=$2; shift 2 ;;
    --host-tools) (($# >= 2)) || { usage >&2; exit 2; }; host_tools=$2; shift 2 ;;
    --lzo-tools) (($# >= 2)) || { usage >&2; exit 2; }; lzo_tools=$2; shift 2 ;;
    --output) (($# >= 2)) || { usage >&2; exit 2; }; output_dir=$2; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
  esac
done
[[ -n $source_dir && -n $config_file && -n $host_tools && -n $lzo_tools && -n $output_dir ]] || { usage >&2; exit 2; }
source_dir=$(cd -- "$source_dir" 2>/dev/null && pwd -P) || fail source_path
config_file=$(readlink -f -- "$config_file") || fail config_path
host_tools=$(cd -- "$host_tools" 2>/dev/null && pwd -P) || fail host_tools_path
lzo_tools=$(cd -- "$lzo_tools" 2>/dev/null && pwd -P) || fail lzo_tools_path
[[ -f $config_file && -d $source_dir && -d $host_tools && -d $lzo_tools ]] || fail missing_input
[[ ! -e $output_dir && ! -L $output_dir ]] || fail output_exists
output_parent=$(dirname -- "$output_dir")
[[ -d $output_parent && -w $output_parent ]] || fail output_parent
hash_tmp_root=$(cd -- "$output_parent" && pwd -P)

expected_source_tree=576101de68a99e779613bdab4642e94ea2e347781f333d969ffc892d8551d9c4
actual_source_tree=$(tree_hash "$source_dir")
[[ $actual_source_tree == "$expected_source_tree" ]] || fail source_tree_hash
expected_config=18d8284d95417284e8dcfb15699186bc062bad5a1aa4bc00c6bdcc38d01d087e
[[ $(sha_file "$config_file") == "$expected_config" ]] || fail config_hash
[[ $(sha_file "$host_tools/usr/bin/bc") == 9d0122b2c696d2127dabdd36efecc1e3084206707cb4428526afe0f2af3d953c ]] || fail bc_hash
[[ $(sha_file "$lzo_tools/lzop/usr/bin/lzop") == fbcad458eee62c728e8b5695c82805ef5c8640706b45169d509239b9fe0d1a86 ]] || fail lzop_hash
[[ $(sha_file "$lzo_tools/liblzo2/lib/x86_64-linux-gnu/liblzo2.so.2.0.0") == 5764ec1292351fef0cc9395139bf6d2c4bae9edd9393892ec2dcbc8959323707 ]] || fail liblzo_hash
[[ $(sha_file "$script_dir/assets/lzop-wrapper") == 82934d2e251adbb3e6e86b4248c868de6772426934b3f49a92f9f3f20dc1247b ]] || fail wrapper_hash

patches=(
  overlays/01-log2.patch overlays/02-vivante-db.patch overlays/03-vivante-debug.patch
  overlays/04-vivante-event.patch overlays/05-arm-boot-wrapper.patch overlays/06-lzo-piggy-wrapper.patch
  source-compat/01-proc-v7.patch source-compat/02-uaccess.patch
  overlays/07-mmc-reset-irqs.patch
)
patch_hashes=(
  cc122eb596e4365800656f818de4cf8bf73b528f7550466c35306d096d87d988
  eef8d1a9f3cc8501ad4b0c0efae4d4efaf468deb043864b55ec37587ca3fb5eb
  33e5d72cbc6c81247b303113499d8773768946b04f04ad75450ecb82b7635190
  a81f70e1232a7de5cff97aaf7d9b9df430048d8432273aa4d5661d19c8af0fb1
  5f7e0751e711c420c2dd489529001f20596016cd38265a19d2d75ec17d181dc8
  f485d7d51e43684e92f18cf4729b3bde785c692e03eb91f53f24558a4a14a24c
  c2db53a049f00ba6378f93e92c42df641a418ab7245b7edb7754bf3a680cdbbc
  e7fb83a03a7f33d97be963f3239ee89e1554c7c72b7cc88f3191059a9aa40dbe
  7256555c061e1ff7fb1ff8201ad6a3385236800945623c081b0344a9c31f046b
)
for i in "${!patches[@]}"; do
  [[ $(sha_file "$script_dir/assets/patches/${patches[$i]}") == "${patch_hashes[$i]}" ]] || fail patch_hash
done

# Verify every patch input before making the isolated writable source copy.
targets=(
  include/linux/log2.h
  drivers/mxc/gpu-viv/hal/kernel/gc_hal_kernel_db.c
  drivers/mxc/gpu-viv/hal/os/linux/kernel/gc_hal_kernel_debug.h
  drivers/mxc/gpu-viv/hal/kernel/gc_hal_kernel_event.c
  arch/arm/boot/compressed/head.S
  arch/arm/boot/compressed/piggy.lzo.S
  arch/arm/mm/proc-v7.S
  arch/arm/include/asm/uaccess.h
  drivers/mmc/host/sdhci-esdhc-imx.c
)
base_hashes=(
  08fa0ed8de04bff62582aec2373100023b906e55c7e922941154f2008975e0ae
  34fab3bcca906cacda97fedb46c88248a9c33db935de04ff5c6f600bf6e7ec57
  b80f91a795f988b19289678b838a46807f44a2acbefc883aaa488a5fdc75d8ec
  af1b464ed214fe33ea22bb36dc28745ad3e491d9753999808517c5c5911c8f08
  b6908475c95b7258f2fe2a1ea25cacdb5e54e64a256f544453c903264e4a7d14
  f38cb05a9f2415895fe4581a5642cd0aeed2d2b8d1c665397519b576568821e2
  d02e6ed8c02ee88e80b69e868878d6831543211a297b3524afdc4b91f94bc7b6
  e4d7db7e2b71527de462618a1d005c8eee40f21d6e96619b3be30ec1a9495744
  3f32167ae1b66753d84e128f31ba4a14b17ceb34daefe412f40041e62c645f1a
)
target_hashes=(
  b33aeafcb6bea3942fd53e3d4227ec5843ca6f6b34d0663156b84d8f5e4c3c16
  acef420a941055a2c94026e174ed90abc122e485c0ec227d6878c196ada57037
  c5b7ebb7747936d30b35b2dc9c2048be72050f377bba0640a8e4c7fa09ce4049
  f93b58c13b540c52c2b443f33f42b184334249325b4700321e40ee2ea5cf8802
  47ba54678022e841903f937c00a7f5355e0e67f9cbb4b8ee1a69201990dac9b3
  4593b324f6db1bb186e28a39133531bcd5f15f18b4fa2cf94d38a683b5df5796
  648e395a38990b99971140b7d5c656b6e67edd0538f34096ca17d22d1ed96750
  66d44bcb6244b113939c94590c823ac9f03968711cd76864062281a04a206d3a
  de90930470ab1226192165191ac9123fd65d735904d079ec31c63ceff64f524a
)
for i in "${!targets[@]}"; do
  [[ $(sha_file "$source_dir/${targets[$i]}") == "${base_hashes[$i]}" ]] || fail source_file_hash
done

# Resolve the pinned image only after all host-side inputs pass validation.
docker_bin=${DOCKER:-docker}
command -v "$docker_bin" >/dev/null 2>&1 || fail docker_missing
image=koreader/kokindle@sha256:9ce240c9d5066b8221c4cdac20e8c035845e3456b7e3231503660e4234fd568b
image_id=$("$docker_bin" image inspect --format '{{.Id}}' "$image") || fail image_missing
[[ $image_id == sha256:31b613200f5e320ba86b3b9971db670cb360483f75ce6df394d1e563af23a179 ]] || fail image_id

mkdir -- "$output_dir"
output_dir=$(cd -- "$output_dir" && pwd -P)
receipt=$output_dir/terminal-receipt.txt
phase=preparing
finish() {
  local rc=$?
  {
    printf 'schema=ereaderos.kernel-build-terminal-receipt.v1\n'
    printf 'phase=%s\nexit_code=%s\n' "$phase" "$rc"
    printf 'source_tree_sha256=%s\nconfig_sha256=%s\n' "$actual_source_tree" "$expected_config"
    printf 'container_image_id=%s\n' "$image_id"
    printf 'hostname=ereaderos-build\nnetwork=none\ntargets=zImage,modules,imx6sll-moonshine-wfo.dtb\n'
    for rel in arch/arm/boot/zImage arch/arm/boot/dts/imx6sll-moonshine-wfo.dtb System.map; do
      for build in c d; do
        file=$output_dir/build-$build/obj/$rel
        if [[ -f $file ]]; then printf 'build_%s_%s_sha256=%s\n' "$build" "${rel//\//_}" "$(sha_file "$file")"; fi
      done
    done
    if [[ -f $output_dir/build-c/exit-code ]]; then printf 'build_c_exit_code=%s\n' "$(cat "$output_dir/build-c/exit-code")"; fi
    if [[ -f $output_dir/build-d/exit-code ]]; then printf 'build_d_exit_code=%s\n' "$(cat "$output_dir/build-d/exit-code")"; fi
    if ((${#modules_c[@]})); then printf 'module_count=%s\n' "${#modules_c[@]}"; fi
  } >"$receipt"
  cleanup_tree_temps
}
trap finish EXIT

phase=source_copy
cp -a -- "$source_dir" "$output_dir/source"
chmod -R u+w -- "$output_dir/source"
for i in "${!patches[@]}"; do
  patch --batch --forward -p1 -d "$output_dir/source" <"$script_dir/assets/patches/${patches[$i]}" || fail patch_apply
  [[ $(sha_file "$output_dir/source/${targets[$i]}") == "${target_hashes[$i]}" ]] || fail overlaid_file_hash
done
[[ $(tree_hash "$output_dir/source") == ce3947e429946a40e7252cf184d424906db010d46be3d87d1da81bf82444f19b ]] || fail patched_tree_hash
[[ $(tree_hash "$source_dir") == "$expected_source_tree" ]] || fail source_mutated
chmod -R a-w -- "$output_dir/source"

for build in c d; do
  build_dir=$output_dir/build-$build
  mkdir -p -- "$build_dir/obj"
  awk '
    /^CONFIG_LOCALVERSION=/ { if (!done) print "CONFIG_LOCALVERSION=\"-ereaderos-candidate1\""; done=1; next }
    /^# CONFIG_LOCALVERSION is not set$/ { if (!done) print "CONFIG_LOCALVERSION=\"-ereaderos-candidate1\""; done=1; next }
    { print }
    END { if (!done) print "CONFIG_LOCALVERSION=\"-ereaderos-candidate1\"" }
  ' "$config_file" >"$build_dir/obj/.config"
  cp -- "$build_dir/obj/.config" "$build_dir/config.expected"
done

phase=building
post_build_pins_match() {
  [[ $(tree_hash "$source_dir") == "$expected_source_tree" ]] || return 1
  [[ $(sha_file "$config_file") == "$expected_config" ]] || return 1
  [[ $(sha_file "$host_tools/usr/bin/bc") == 9d0122b2c696d2127dabdd36efecc1e3084206707cb4428526afe0f2af3d953c ]] || return 1
  [[ $(sha_file "$lzo_tools/lzop/usr/bin/lzop") == fbcad458eee62c728e8b5695c82805ef5c8640706b45169d509239b9fe0d1a86 ]] || return 1
  [[ $(sha_file "$lzo_tools/liblzo2/lib/x86_64-linux-gnu/liblzo2.so.2.0.0") == 5764ec1292351fef0cc9395139bf6d2c4bae9edd9393892ec2dcbc8959323707 ]] || return 1
  [[ $(sha_file "$script_dir/assets/lzop-wrapper") == 82934d2e251adbb3e6e86b4248c868de6772426934b3f49a92f9f3f20dc1247b ]] || return 1
  for i in "${!patches[@]}"; do
    [[ $(sha_file "$script_dir/assets/patches/${patches[$i]}") == "${patch_hashes[$i]}" ]] || return 1
  done
}

build_one() {
  local name=$1 bdir=$output_dir/build-$1
  local log=$bdir/build.log
  local rc=0
  if "$docker_bin" run --rm --network none --user "$(id -u):$(id -g)" \
    --hostname ereaderos-build \
    -v "$output_dir/source:/source:ro" \
    -v "$bdir:/task-build" \
    -v "$host_tools:/host-tools:ro" \
    -v "$lzo_tools:/lzo-tools:ro" \
    -v "$script_dir/assets/lzop-wrapper:/build-tools/lzop:ro" \
    -w /source \
    -e LD_LIBRARY_PATH=/lzo-tools/liblzo2/lib/x86_64-linux-gnu \
    -e PATH=/build-tools:/lzo-tools/lzop/usr/bin:/host-tools/usr/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
    -e KBUILD_BUILD_USER=ereaderos -e KBUILD_BUILD_HOST=build -e KBUILD_BUILD_VERSION=1 \
    -e 'KBUILD_BUILD_TIMESTAMP=Tue Oct 6 00:00:00 UTC 2026' -e SOURCE_DATE_EPOCH=1791244800 -e TZ=UTC \
    --entrypoint /bin/sh "$image" -c \
    'set -e; export PATH=/build-tools:/lzo-tools/lzop/usr/bin:/host-tools/usr/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin; export ARCH=arm CROSS_COMPILE=/opt/x-tools/arm-kindlehf-linux-gnueabihf/bin/arm-kindlehf-linux-gnueabihf- HOSTCFLAGS="-Wall -Wmissing-prototypes -Wstrict-prototypes -O2 -fomit-frame-pointer -std=gnu89 -fcommon"; make -j3 O=/task-build/obj HOSTCFLAGS="$HOSTCFLAGS" olddefconfig; make -j3 O=/task-build/obj HOSTCFLAGS="$HOSTCFLAGS" zImage modules imx6sll-moonshine-wfo.dtb' >"$log" 2>&1; then
    rc=0
  else
    rc=$?
  fi
  printf '%s\n' "$rc" >"$bdir/exit-code" || return 74
  ((rc == 0)) || return "$rc"
  cmp -s -- "$bdir/config.expected" "$bdir/obj/.config" || return 70
  return "$rc"
}
if ! build_one c; then
  phase=build-c-failed
  post_build_pins_match || phase=build-c-failed-pins-changed
  exit 1
fi
post_build_pins_match || { phase=build-c-pins-changed; exit 1; }
if ! build_one d; then
  phase=build-d-failed
  post_build_pins_match || phase=build-d-failed-pins-changed
  exit 1
fi
post_build_pins_match || { phase=build-d-pins-changed; exit 1; }
phase=post_build_pin_check
[[ $(tree_hash "$output_dir/source") == ce3947e429946a40e7252cf184d424906db010d46be3d87d1da81bf82444f19b ]] || { phase=overlay_pin_changed; exit 1; }
phase=compare
for rel in arch/arm/boot/zImage arch/arm/boot/dts/imx6sll-moonshine-wfo.dtb System.map; do
  [[ $(sha_file "$output_dir/build-c/obj/$rel") == "$(sha_file "$output_dir/build-d/obj/$rel")" ]] || { phase=output-mismatch; exit 1; }
done
[[ $(sha_file "$output_dir/build-c/obj/arch/arm/boot/zImage") == 419d07fb0c6d474e14892bb7a560d16b0fa69ce273517a3639c3514bea377125 ]] || { phase=zimage_reference_mismatch; exit 1; }
[[ $(sha_file "$output_dir/build-c/obj/arch/arm/boot/dts/imx6sll-moonshine-wfo.dtb") == f3da45265567ea3702ef209d0f179d268f8cf1b4b711b4c66cbc3be97425f7d9 ]] || { phase=dtb_reference_mismatch; exit 1; }
[[ $(sha_file "$output_dir/build-c/obj/System.map") == 486d72cc29e0cf51a8072e8b2d57c68675159edad1214c205024ee7ebf24c6e8 ]] || { phase=system_map_reference_mismatch; exit 1; }
mapfile -t modules_c < <(cd -- "$output_dir/build-c/obj" && find . -type f -name '*.ko' -print | LC_ALL=C sort)
mapfile -t modules_d < <(cd -- "$output_dir/build-d/obj" && find . -type f -name '*.ko' -print | LC_ALL=C sort)
[[ ${#modules_c[@]} == 65 && ${#modules_c[@]} == ${#modules_d[@]} ]] || { phase=module-set-mismatch; exit 1; }
for i in "${!modules_c[@]}"; do
  [[ ${modules_c[$i]} == "${modules_d[$i]}" ]] || { phase=module-set-mismatch; exit 1; }
  [[ $(sha_file "$output_dir/build-c/obj/${modules_c[$i]}") == "$(sha_file "$output_dir/build-d/obj/${modules_d[$i]}")" ]] || { phase=module-hash-mismatch; exit 1; }
done
phase=completed
exit 0
