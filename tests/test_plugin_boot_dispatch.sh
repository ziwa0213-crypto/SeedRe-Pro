#!/bin/bash
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK="$ROOT/temp/scratch/test-plugin-boot-dispatch-$$"
mkdir -p "$WORK/sys/class/block/fake1" "$WORK/run" "$WORK/mnt/SeedRecoverEasy/State"
trap 'rm -rf "$WORK"' EXIT

fail(){ echo "FAIL: $*" >&2; exit 1; }
hex(){ od -An -tx1 -v | tr -d ' \n'; }
say(){ :; }
mkdir -p "$WORK/mnt/SeedRecoverEasy/Plugins/org.seedre.point-restore/offline"
printf 'offline payload\n' > "$WORK/mnt/SeedRecoverEasy/Plugins/org.seedre.point-restore/offline/initrd.gz"
payload_sha=$(sha256sum "$WORK/mnt/SeedRecoverEasy/Plugins/org.seedre.point-restore/offline/initrd.gz" | cut -d' ' -f1)
plugin_hex=$(printf '%s' 'org.seedre.point-restore' | hex)
version_hex=$(printf '%s' '1.2.3' | hex)
job_hex=$(printf '%s' 'job-7' | hex)
schema_hex=$(printf '%s' 'point-job-1' | hex)
payload_id_hex=$(printf '%s' 'offline' | hex)
payload_path_hex=$(printf '%s' 'offline/initrd.gz' | hex)
printf '%s\n' 'target_offset=1048576' 'target_size=1048576' 'target_guid=11111111-2222-3333-4444-555555555555' 'target_disk_serial=Serial-1 ' > "$WORK/target.text"
target_hex=$(hex < "$WORK/target.text")
offline="{\"boot_job_schema_hex\":\"$schema_hex\",\"job_id_hex\":\"$job_hex\",\"lease_id\":\"boot-lease-7\",\"payload_id_hex\":\"$payload_id_hex\",\"payload_path_hex\":\"$payload_path_hex\",\"payload_sha256\":\"$payload_sha\",\"plugin_id_hex\":\"$plugin_hex\",\"plugin_owned\":true,\"plugin_version_hex\":\"$version_hex\",\"state\":\"armed\",\"target_identity_hex\":\"$target_hex\"}"
base="{\"offline\":$offline,\"active_id\":\"boot-lease-7\",\"leases\":[{\"lease_id\":\"boot-lease-7\",\"state\":\"armed\"}],\"schema\":\"seedre-boot-broker-1\",\"sequence\":\"7\"}"
printf '%s' "$base" > "$WORK/base.expected"
digest=$(sha256sum "$WORK/base.expected" | cut -d' ' -f1)
sed 's/}$//' "$WORK/base.expected" > "$WORK/journal.json"
printf ',"file_sha256":"%s"}\n' "$digest" >> "$WORK/journal.json"
cp "$WORK/journal.json" "$WORK/mnt/SeedRecoverEasy/State/boot-broker.json"
cp "$WORK/journal.json" "$WORK/run/zj-boot-broker.json"

export ZJ_BOOT_TMP="$WORK/run"
export ZJ_BOOT_MNT="$WORK/mnt"
export ZJ_BOOT_SYSFS="$WORK/sys"
. "$ROOT/bootfiles/zjtarget.sh"
. "$ROOT/bootfiles/zjbootdispatch.sh"

# PIT-197: the temporary UEFI kernel must be non-loadable before the plugin
# dispatcher can switch_root or take its failure path. The persistent kernel
# must remain untouched and non-temp launches must not remove the temp one.
mkdir -p "$WORK/disarm/EFI/SeedRecover"
printf 'persistent\n' > "$WORK/disarm/EFI/SeedRecover/vmlinuz-zjrestore.efi"
printf 'temporary\n' > "$WORK/disarm/EFI/SeedRecover/vmlinuz-zjtemp.efi"
disarm_rc=0
disarm_temp_kernel_at "$WORK/disarm" menu || disarm_rc=$?
[ "$disarm_rc" = 0 ] || fail disarm-nontemp-status
[ -f "$WORK/disarm/EFI/SeedRecover/vmlinuz-zjtemp.efi" ] || fail disarm-nontemp-removed
disarm_rc=0
disarm_temp_kernel_at "$WORK/disarm" temp || disarm_rc=$?
[ "$disarm_rc" = 10 ] || fail disarm-status
[ ! -e "$WORK/disarm/EFI/SeedRecover/vmlinuz-zjtemp.efi" ] || fail disarm-temp-remains
[ -f "$WORK/disarm/EFI/SeedRecover/vmlinuz-zjrestore.efi" ] || fail disarm-removed-persistent

# Compact GRUB layout: only Temp is removed; Menu and the hard-disk kernel
# remain.  A second call reports no remaining temporary loader.
mkdir -p "$WORK/disarm/EFI/SeedRecover/Temp" \
         "$WORK/disarm/EFI/SeedRecover/Menu"
printf 'temp-shim\n' > "$WORK/disarm/EFI/SeedRecover/Temp/shimx64.efi"
printf 'temp-grub\n' > "$WORK/disarm/EFI/SeedRecover/Temp/grubx64.efi"
printf 'temp-cfg\n' > "$WORK/disarm/EFI/SeedRecover/Temp/grub.cfg"
printf 'menu-shim\n' > "$WORK/disarm/EFI/SeedRecover/Menu/shimx64.efi"
printf 'menu-grub\n' > "$WORK/disarm/EFI/SeedRecover/Menu/grubx64.efi"
printf 'menu-cfg\n' > "$WORK/disarm/EFI/SeedRecover/Menu/grub.cfg"
disarm_rc=0
disarm_temp_kernel_at "$WORK/disarm" menu || disarm_rc=$?
[ "$disarm_rc" = 0 ] || fail disarm-grub-nontemp-status
[ -f "$WORK/disarm/EFI/SeedRecover/Temp/shimx64.efi" ] || fail disarm-grub-nontemp-removed
disarm_rc=0
disarm_temp_kernel_at "$WORK/disarm" temp || disarm_rc=$?
[ "$disarm_rc" = 10 ] || fail disarm-grub-status
[ ! -e "$WORK/disarm/EFI/SeedRecover/Temp/shimx64.efi" ] || fail disarm-grub-shim-remains
[ ! -e "$WORK/disarm/EFI/SeedRecover/Temp/grubx64.efi" ] || fail disarm-grub-loader-remains
[ ! -e "$WORK/disarm/EFI/SeedRecover/Temp/grub.cfg" ] || fail disarm-grub-config-remains
[ -f "$WORK/disarm/EFI/SeedRecover/Menu/shimx64.efi" ] || fail disarm-grub-removed-menu-shim
[ -f "$WORK/disarm/EFI/SeedRecover/Menu/grubx64.efi" ] || fail disarm-grub-removed-menu-loader
[ -f "$WORK/disarm/EFI/SeedRecover/Menu/grub.cfg" ] || fail disarm-grub-removed-menu-cfg
disarm_rc=0
disarm_temp_kernel_at "$WORK/disarm" temp || disarm_rc=$?
[ "$disarm_rc" = 0 ] || fail disarm-grub-idempotent

ZJ_BOOT_JOURNAL_SHA256=
zj_boot_verify_envelope "$WORK/journal.json" "$WORK/base.actual" || fail envelope
[ "$(sha256sum "$WORK/base.expected" | cut -d' ' -f1)" = \
  "$(sha256sum "$WORK/base.actual" | cut -d' ' -f1)" ] || fail base-roundtrip
zj_boot_extract_offline "$WORK/base.actual" "$WORK/fields" "$WORK/active" || fail extract
zj_boot_validate_fields "$WORK/fields" "$WORK/active" || fail fields
[ "$ZJ_BOOT_LEASE" = boot-lease-7 ] || fail lease
[ "$ZJ_BOOT_STATE" = armed ] || fail state

sed 's/"armed"/"ready"/' "$WORK/journal.json" > "$WORK/bad-sha.json"
if zj_boot_verify_envelope "$WORK/bad-sha.json" "$WORK/bad.base"; then fail tampered-sha; fi
[ "$ZJ_BOOT_ERROR" = journal-sha-mismatch ] || fail sha-error

sed -n 's/^target_offset=//p' "$WORK/target.text" > "$WORK/sys/class/block/fake1/start.bytes"
echo 2048 > "$WORK/sys/class/block/fake1/start"
echo 2048 > "$WORK/sys/class/block/fake1/size"
target_read_guid(){ echo '11111111-2222-3333-4444-555555555555'; }
target_read_serial(){ echo 'serial-1'; }
zj_boot_verify_target /dev/fake1 "$target_hex" || fail target
wrong_hex=$(printf '%s\n' 'target_offset=1048576' 'target_size=1048576' 'target_guid=99999999-2222-3333-4444-555555555555' 'target_disk_serial=Serial-1' | hex)
if zj_boot_verify_target /dev/fake1 "$wrong_hex"; then fail target-mismatch; fi
[ "$ZJ_BOOT_ERROR" = target-identity-reject-guid ] || fail target-error

ZJ_TEST_MOUNT_MODE=ok
timeout(){
    printf '%s\n' "$*" >> "$WORK/mount-calls"
    if [ "${ZJ_TEST_LAYOUT:-}" = split ]; then
        case "$*" in
            *"mount -t ntfs3 -o ro /dev/fake1 $WORK/mnt"*)
                rm -rf "$WORK/mnt" && mkdir -p "$WORK/mnt" && \
                    cp -a "$WORK/fs-old/." "$WORK/mnt/" && return 0 ;;
            *"mount -t ntfs3 -o ro /dev/fake2 $WORK/mnt"*)
                rm -rf "$WORK/mnt" && mkdir -p "$WORK/mnt" && \
                    cp -a "$WORK/fs-new/." "$WORK/mnt/" && return 0 ;;
        esac
    fi
    case "$ZJ_TEST_MOUNT_MODE:$*" in
        *"blkid "*) echo ntfs; return 0 ;;
        ok:*"mount -t ntfs3 -o rw "*) return 0 ;;
        ok:*) return 0 ;;
        fallback:*"mount -t ntfs3 -o rw,force "*) return 1 ;;
        fallback:*"mount -t ntfs3 -o rw "*) return 1 ;;
        fallback:*"ntfs-3g -o force "*) return 0 ;;
        fallback:*) return 1 ;;
        fail:*) return 1 ;;
    esac
}
umount(){ return 0; }
sync(){ :; }
list_parts(){ echo /dev/fake1; }
ZJ_BOOT_LEASE=boot-lease-7
ZJ_BOOT_JOURNAL_SHA256=$digest
: > "$WORK/mount-calls"
# An installation of the other edition must not supersede the Easy job.
mkdir -p "$WORK/mnt/Program Files/SeedRecover/State"
printf 'another edition' > "$WORK/mnt/Program Files/SeedRecover/State/boot-broker.json"
zj_boot_locate_journal || fail locate
[ "$ZJ_BOOT_STATE_DIR_REL" = "SeedRecoverEasy/State" ] || fail located-state-rel
[ "$ZJ_BOOT_SELECTED_DEV" = "/dev/fake1" ] || fail located-device
: > "$WORK/mount-calls"
zj_boot_prepare_payload /dev/fake1 "$plugin_hex" "$payload_path_hex" "$payload_sha" || fail prepare
[ -f "$WORK/mnt/SeedRecoverEasy/State/boot-attempt.json" ] || fail attempt
grep -q 'seedre-plugin-boot-attempt-1' "$WORK/mnt/SeedRecoverEasy/State/boot-attempt.json" || fail attempt-schema
grep -q "$digest" "$WORK/mnt/SeedRecoverEasy/State/boot-attempt.json" || fail attempt-digest
[ "$(sha256sum "$WORK/run/zj-boot-plugin.cpio.gz" | cut -d' ' -f1)" = "$payload_sha" ] || fail copied-payload

rm -f "$WORK/mnt/SeedRecoverEasy/State/boot-attempt.json" "$WORK/mount-calls"
ZJ_TEST_MOUNT_MODE=fallback
zj_boot_prepare_payload /dev/fake1 "$plugin_hex" "$payload_path_hex" "$payload_sha" ||
    fail dirty-ntfs-fallback
[ "$(sed -n '1p' "$WORK/mount-calls")" = "60 mount -t ntfs3 -o rw /dev/fake1 $WORK/mnt" ] ||
    fail fallback-first-mount
[ "$(sed -n '2p' "$WORK/mount-calls")" = "60 mount -t ntfs3 -o rw,force /dev/fake1 $WORK/mnt" ] ||
    fail fallback-force-mount
case "$(sed -n '3p' "$WORK/mount-calls")" in
    "60 ntfs-3g -o force /dev/fake1 $WORK/mnt") ;;
    *) fail fallback-fuse-mount ;;
esac
[ -f "$WORK/mnt/SeedRecoverEasy/State/boot-attempt.json" ] ||
    fail fallback-attempt

rm -f "$WORK/mnt/SeedRecoverEasy/State/boot-attempt.json"
ZJ_TEST_MOUNT_MODE=fail
if zj_boot_prepare_payload /dev/fake1 "$plugin_hex" "$payload_path_hex" "$payload_sha"; then
    fail rw-mount-must-fail
fi
[ "$ZJ_BOOT_ERROR" = target-rw-mount-failed ] || fail rw-mount-error
[ ! -e "$WORK/mnt/SeedRecoverEasy/State/boot-attempt.json" ] ||
    fail attempt-written-after-mount-failure

ZJ_TEST_MOUNT_MODE=ok
if zj_boot_prepare_payload /dev/fake1 "$plugin_hex" "$payload_path_hex" "$(printf '%064d' 0)"; then fail sha; fi
[ "$ZJ_BOOT_ERROR" = payload-sha-mismatch ] || fail payload-sha-error
bad_path_hex=$(printf '%s' '../evil' | hex)
if zj_boot_prepare_payload /dev/fake1 "$plugin_hex" "$bad_path_hex" "$payload_sha"; then fail traversal; fi
[ "$ZJ_BOOT_ERROR" = payload-path-component ] || fail traversal-error

# BusyBox switch_root must replace this shell so it remains PID 1.  Completion
# also runs in a minimal plugin initramfs where only /bin/busybox is guaranteed.
grep -Fq 'exec /bin/busybox switch_root -c /dev/console' \
    "$ROOT/bootfiles/zjbootdispatch.sh" || fail switch-root-pid1
grep -Fq 'journal-backup-copy-failed' "$ROOT/bootfiles/zjbootdispatch.sh" || \
    fail journal-backup-copy
grep -Fq 'SEEDRE_BOOT_JOURNAL_BACKUP=' "$ROOT/bootfiles/zjbootdispatch.sh" || \
    fail journal-backup-export
grep -Fq 'SEEDRE_BOOT_JOURNAL_FILE_SHA256=' "$ROOT/bootfiles/zjbootdispatch.sh" || \
    fail journal-file-sha-export
grep -Fq 'zj_complete_bin wc -c' "$ROOT/bootfiles/zj-plugin-complete.sh" || \
    fail completion-busybox-wc
grep -Fq 'zj_complete_bin mv -f' "$ROOT/bootfiles/zj-plugin-complete.sh" || \
    fail completion-busybox-publish
attempt_line=$(grep -n 'mv -f "$attempt_tmp" "$dir/boot-attempt.json"' \
    "$ROOT/bootfiles/zj-plugin-complete.sh" | cut -d: -f1)
result_line=$(grep -n 'mv -f "$tmp" "$dir/boot-plugin-result.json"' \
    "$ROOT/bootfiles/zj-plugin-complete.sh" | cut -d: -f1)
journal_line=$(grep -n 'mv -f "$journal_tmp" "$journal"' \
    "$ROOT/bootfiles/zj-plugin-complete.sh" | cut -d: -f1)
[ -n "$attempt_line" ] && [ -n "$result_line" ] && [ -n "$journal_line" ] || \
    fail completion-publish-lines
[ "$attempt_line" -lt "$result_line" ] && [ "$result_line" -lt "$journal_line" ] || \
    fail completion-publish-order

# New installations live under C:\Program Files\SeedRecoverEasy, while an old
# failed VM may still contain D:\SeedRecoverEasy\State from an earlier version.
# The canonical copy must win, including its path spaces; a stale legacy start
# file must not turn a valid new lease into "multiple-boot-journals".
mkdir -p "$WORK/mnt/Program Files/SeedRecoverEasy/State"
cp "$WORK/journal.json" \
   "$WORK/mnt/Program Files/SeedRecoverEasy/State/boot-broker.json"
zj_boot_locate_journal || fail canonical-priority-locate
[ "$ZJ_BOOT_STATE_DIR_REL" = "Program Files/SeedRecoverEasy/State" ] || \
    fail canonical-priority-state
[ "$ZJ_BOOT_ROOT_REL" = "Program Files/SeedRecoverEasy" ] || \
    fail canonical-priority-root
[ "$ZJ_BOOT_SELECTED_DEV" = "/dev/fake1" ] || fail canonical-priority-device

# Split-disk form of the real failure: an old D:\SeedRecoverEasy lease and the
# new C:\Program Files\SeedRecoverEasy lease both exist. The standard located
# lease must be selected without scanning unrelated Windows directories.
mkdir -p "$WORK/fs-old/SeedRecoverEasy/State" \
         "$WORK/fs-new/Program Files/SeedRecoverEasy/State"
cp "$WORK/journal.json" "$WORK/fs-old/SeedRecoverEasy/State/boot-broker.json"
cp "$WORK/journal.json" \
   "$WORK/fs-new/Program Files/SeedRecoverEasy/State/boot-broker.json"
ZJ_TEST_LAYOUT=split
list_parts(){ printf '%s\n' /dev/fake1 /dev/fake2; }
zj_boot_locate_journal || fail split-journal-locate
[ "$ZJ_BOOT_STATE_DIR_REL" = "Program Files/SeedRecoverEasy/State" ] || \
    fail split-journal-canonical-priority
[ "$ZJ_BOOT_SELECTED_DEV" = "/dev/fake2" ] || fail split-journal-device

# A damaged stale legacy journal must also be ignored once the canonical
# Program Files journal exists. Only a damaged canonical journal is fatal.
printf 'damaged-legacy-not-json\n' \
    > "$WORK/fs-old/SeedRecoverEasy/State/boot-broker.json"
zj_boot_locate_journal || fail split-bad-legacy-ignored
[ "$ZJ_BOOT_STATE_DIR_REL" = "Program Files/SeedRecoverEasy/State" ] || \
    fail split-bad-legacy-state
[ "$ZJ_BOOT_SELECTED_DEV" = "/dev/fake2" ] || \
    fail split-bad-legacy-device
ZJ_TEST_LAYOUT=

echo 'plugin boot dispatch shell tests: PASS'
