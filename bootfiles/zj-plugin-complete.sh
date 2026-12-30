#!/bin/sh
# Called by a verified plugin offline payload after its work is complete or
# has failed. It publishes one result bound to the active lease and journal.
LC_ALL=C
export LC_ALL
outcome=$1
lease=${SEEDRE_BOOT_LEASE_ID:-}
sha=${SEEDRE_BOOT_JOURNAL_SHA256:-}
journal_file_sha=${SEEDRE_BOOT_JOURNAL_FILE_SHA256:-}
dev=${SEEDRE_BOOT_TARGET:-/dev/seedre-plugin-target}
journal_backup=${SEEDRE_BOOT_JOURNAL_BACKUP:-}
attempt_backup=${SEEDRE_BOOT_ATTEMPT_BACKUP:-}
product_root_rel=${SEEDRE_PRODUCT_ROOT_REL:-}
mnt=/run/zj-plugin-result
zj_complete_has_busybox=0
[ -x /bin/busybox ] && zj_complete_has_busybox=1
zj_complete_bin(){
    if [ "$zj_complete_has_busybox" = 1 ]; then
        /bin/busybox "$@"
    else
        "$@"
    fi
}
fail(){ echo "PLUGIN_RESULT_PUBLISH_FAILED:$1"; exit 1; }
if [ -z "$product_root_rel" ]; then
    conf=${SEEDRE_BOOT_JOB_CONF:-/.seedre-boot/job.conf}
    if [ -f "$conf" ]; then
        product_root_rel=$(zj_complete_bin sed -n 's/^product_root=//p' "$conf" |
            zj_complete_bin head -n 1)
    fi
fi
case "$outcome" in success|failed) ;; *) fail outcome ;; esac
case "$lease" in
    boot-lease-*)
        serial=${lease#boot-lease-}
        case "$serial" in ''|*[!0-9]*) fail lease ;; esac
        ;;
    *) fail lease ;;
esac
case "$sha" in ''|*[!0-9a-f]*) fail journal-sha ;; esac
case "$product_root_rel" in
    ''|/*|*:*) fail product-root ;;
    *..*|*\\*) fail product-root ;;
esac
[ "$(printf '%s' "$sha" | zj_complete_bin wc -c |
    zj_complete_bin tr -d ' \r\n')" = 64 ] || fail journal-sha
[ -b "$dev" ] || fail target
restore_journal=0
if [ -n "$journal_backup" ] || [ -n "$attempt_backup" ]; then
    [ -n "$journal_backup" ] && [ -n "$attempt_backup" ] || fail backup-path
    case "$journal_file_sha" in
        ''|*[!0-9a-f]*) fail journal-file-sha ;;
    esac
    [ "${#journal_file_sha}" = 64 ] || fail journal-file-sha
    [ -f "$journal_backup" ] && [ ! -L "$journal_backup" ] || fail journal-backup
    [ -f "$attempt_backup" ] && [ ! -L "$attempt_backup" ] || fail attempt-backup
    actual_backup=$(zj_complete_bin sha256sum "$journal_backup" |
        zj_complete_bin cut -d ' ' -f 1)
    [ "$actual_backup" = "$journal_file_sha" ] || fail journal-backup-sha
    restore_journal=1
fi
zj_complete_bin mkdir -p "$mnt" || fail mountpoint

# 与核心调度器保持同一恢复顺序。业务 initramfs 可能只提供 BusyBox
# applet 而没有 /bin/mount 等符号链接，因此有 BusyBox 时显式走其 applet。
zj_complete_mount(){
    if [ "$zj_complete_has_busybox" = 1 ]; then
        /bin/busybox timeout 60 /bin/busybox mount "$@" 2>>"$mnt.err"
    else
        timeout 60 mount "$@" 2>>"$mnt.err"
    fi
}
zj_complete_umount(){
    if [ "$zj_complete_has_busybox" = 1 ]; then
        /bin/busybox timeout 60 /bin/busybox umount "$@" 2>>"$mnt.err"
    else
        timeout 60 umount "$@" 2>>"$mnt.err"
    fi
}
zj_complete_ntfs3g(){
    if [ "$zj_complete_has_busybox" = 1 ]; then
        /bin/busybox timeout 60 ntfs-3g "$@" 2>>"$mnt.err"
    else
        timeout 60 ntfs-3g "$@" 2>>"$mnt.err"
    fi
}
if zj_complete_mount -t ntfs3 -o rw "$dev" "$mnt"; then
    :
else
    zj_complete_umount "$mnt" || true
    echo "PLUGIN_RESULT_MOUNT_FALLBACK:ntfs3-rw-force"
    if zj_complete_mount -t ntfs3 -o rw,force "$dev" "$mnt"; then
        :
    else
        zj_complete_umount "$mnt" || true
        echo "PLUGIN_RESULT_MOUNT_FALLBACK:ntfs-3g-force"
        zj_complete_ntfs3g -o force "$dev" "$mnt" || fail rw-mount
    fi
fi
seedre_dir=$mnt/$product_root_rel
if [ "$restore_journal" = 1 ]; then
    zj_complete_bin mkdir -p "$seedre_dir" || {
        zj_complete_umount "$mnt" || true; fail seedre-mkdir; }
else
    [ -d "$seedre_dir" ] && [ ! -L "$seedre_dir" ] || {
        zj_complete_umount "$mnt" || true; fail seedre-dir; }
fi
real=$(zj_complete_bin readlink -f "$seedre_dir" 2>>"$mnt.err")
case "$real" in "$mnt"/*) ;; *) zj_complete_umount "$mnt" || true; fail seedre-path ;; esac
dir=$seedre_dir/State
if [ -e "$dir" ] || [ -L "$dir" ]; then
    [ -d "$dir" ] && [ ! -L "$dir" ] || {
        zj_complete_umount "$mnt" || true; fail state-dir; }
elif [ "$restore_journal" = 1 ]; then
    zj_complete_bin mkdir "$dir" || {
        zj_complete_umount "$mnt" || true; fail state-mkdir; }
else
    zj_complete_umount "$mnt" || true; fail state-dir
fi
real=$(zj_complete_bin readlink -f "$dir" 2>>"$mnt.err")
case "$real" in "$mnt"/*) ;; *) zj_complete_umount "$mnt" || true; fail state-path ;; esac

publish_journal=0
if [ "$restore_journal" = 1 ]; then
    journal=$dir/boot-broker.json
    if [ -L "$journal" ] || { [ -e "$journal" ] && [ ! -f "$journal" ]; }; then
        zj_complete_umount "$mnt" || true; fail journal-destination
    fi
    keep_journal=0
    if [ -f "$journal" ]; then
        current_journal_sha=$(zj_complete_bin sha256sum "$journal" |
            zj_complete_bin cut -d ' ' -f 1)
        [ "$current_journal_sha" = "$journal_file_sha" ] && keep_journal=1
    fi
    if [ "$keep_journal" = 0 ]; then
        # Remove any journal restored from the old Windows point before the
        # matching attempt/result pair. A crash before the final journal
        # publish therefore leaves no conflicting active lease on disk.
        zj_complete_bin rm -f "$journal" "$journal.tmp" || {
            zj_complete_umount "$mnt" || true; fail journal-clear; }
        zj_complete_bin sync
        publish_journal=1
    fi

    attempt_tmp=$dir/boot-attempt.json.tmp
    if ! {
        printf '{\n'
        printf '  "schema": "seedre-plugin-boot-attempt-1",\n'
        printf '  "lease_id": "%s",\n' "$lease"
        printf '  "journal_sha256": "%s"\n' "$sha"
        printf '}\n'
    } > "$attempt_tmp"; then
        zj_complete_bin rm -f "$attempt_tmp"
        zj_complete_umount "$mnt" || true
        fail attempt-write
    fi
    zj_complete_bin sync
    zj_complete_bin mv -f "$attempt_tmp" "$dir/boot-attempt.json" || {
        zj_complete_bin rm -f "$attempt_tmp"
        zj_complete_umount "$mnt" || true
        fail attempt-publish
    }
    zj_complete_bin sync
fi

tmp=$dir/boot-plugin-result.json.tmp
if ! {
    printf '{\n'
    printf '  "schema": "seedre-plugin-boot-result-1",\n'
    printf '  "lease_id": "%s",\n' "$lease"
    printf '  "journal_sha256": "%s",\n' "$sha"
    printf '  "outcome": "%s"\n' "$outcome"
    printf '}\n'
} > "$tmp"; then
        zj_complete_bin rm -f "$tmp"
        zj_complete_umount "$mnt" || true
        fail write
fi
zj_complete_bin sync
if ! zj_complete_bin mv -f "$tmp" "$dir/boot-plugin-result.json"; then
    zj_complete_bin rm -f "$tmp"
    zj_complete_umount "$mnt" || true
    fail publish
fi
zj_complete_bin sync

if [ "$publish_journal" = 1 ]; then
    journal_tmp=$dir/boot-broker.json.tmp
    zj_complete_bin cp "$journal_backup" "$journal_tmp" || {
        zj_complete_bin rm -f "$journal_tmp"
        zj_complete_umount "$mnt" || true
        fail journal-copy
    }
    journal_actual=$(zj_complete_bin sha256sum "$journal_tmp" |
        zj_complete_bin cut -d ' ' -f 1)
    if [ "$journal_actual" != "$journal_file_sha" ]; then
        zj_complete_bin rm -f "$journal_tmp"
        zj_complete_umount "$mnt" || true
        fail journal-copy-sha
    fi
    zj_complete_bin sync
    zj_complete_bin mv -f "$journal_tmp" "$journal" || {
        zj_complete_bin rm -f "$journal_tmp"
        zj_complete_umount "$mnt" || true
        fail journal-publish
    }
    zj_complete_bin sync
fi
if ! zj_complete_umount "$mnt"; then
    fail unmount
fi
echo "PLUGIN_RESULT_PUBLISHED:$outcome:$lease"
