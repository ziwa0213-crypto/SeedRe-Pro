#!/bin/sh
# Pre-boot plugin lease verifier and dispatcher. Sourced by /init only after
# storage modules and /zjtarget.sh are ready. It never selects a disk by drive
# letter or order: the journal must live on the one partition whose frozen
# offset/size/GUID-or-serial identity matches the active lease.

LC_ALL=C
export LC_ALL
ZJ_BOOT_ERROR=
ZJ_BOOT_JOURNAL_SHA256=
ZJ_BOOT_ROOT_REL=
ZJ_BOOT_STATE_DIR_REL=
ZJ_BOOT_MNT=${ZJ_BOOT_MNT:-/mnt/zj-plugin}
ZJ_BOOT_TMP=${ZJ_BOOT_TMP:-/tmp}
ZJ_BOOT_SYSFS=${ZJ_BOOT_SYSFS:-/sys}
ZJ_BOOT_NEWROOT=${ZJ_BOOT_NEWROOT:-/zj-plugin-root}

zj_boot_error(){
    ZJ_BOOT_ERROR=$1
    say "PLUGIN_BOOT_ERROR:$1"
    return 1
}

zj_boot_size(){
    wc -c < "$1" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" | tr -d ' \r\n'
}

zj_boot_decimal(){
    case "${1:-}" in ''|*[!0-9]*) return 1 ;; esac
    return 0
}

zj_boot_verify_target(){
    _zt_dev=$1
    _zt_hex=$2
    _zt_file="$ZJ_BOOT_TMP/zj-boot-target.identity"
    zj_boot_hex_to_file "$_zt_hex" "$_zt_file" ||
        { zj_boot_error "target-identity-hex-decode"; return 1; }
    _zt_size=$(zj_boot_size "$_zt_file")
    if ! zj_boot_decimal "$_zt_size" || [ "$_zt_size" -lt 2 ] ||
       [ "$_zt_size" -gt 4096 ] ||
       ! zj_boot_printable_file "$_zt_file" 2; then
        zj_boot_error "target-identity-bytes-invalid"
        return 1
    fi
    _zt_lines=$(wc -l < "$_zt_file" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" |
        tr -d ' \r\n')
    [ "$_zt_lines" = 4 ] ||
        { zj_boot_error "target-identity-shape"; return 1; }
    _zt_l1=$(sed -n '1p' "$_zt_file")
    _zt_l2=$(sed -n '2p' "$_zt_file")
    _zt_l3=$(sed -n '3p' "$_zt_file")
    _zt_l4=$(sed -n '4p' "$_zt_file")
    case "$_zt_l1" in target_offset=*) _zt_off=${_zt_l1#target_offset=} ;;
        *) zj_boot_error "target-identity-shape"; return 1 ;;
    esac
    case "$_zt_l2" in target_size=*) _zt_len=${_zt_l2#target_size=} ;;
        *) zj_boot_error "target-identity-shape"; return 1 ;;
    esac
    case "$_zt_l3" in target_guid=*) _zt_want_guid=${_zt_l3#target_guid=} ;;
        *) zj_boot_error "target-identity-shape"; return 1 ;;
    esac
    case "$_zt_l4" in
        target_disk_serial=*) _zt_want_serial=${_zt_l4#target_disk_serial=} ;;
        *) zj_boot_error "target-identity-shape"; return 1 ;;
    esac
    zj_boot_decimal "$_zt_off" && zj_boot_decimal "$_zt_len" ||
        { zj_boot_error "target-offset-size-invalid"; return 1; }
    _zt_name=${_zt_dev##*/}
    _zt_start=$(cat "$ZJ_BOOT_SYSFS/class/block/$_zt_name/start" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    _zt_sectors=$(cat "$ZJ_BOOT_SYSFS/class/block/$_zt_name/size" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    zj_boot_decimal "$_zt_start" && zj_boot_decimal "$_zt_sectors" ||
        { zj_boot_error "target-sysfs-missing"; return 1; }
    [ "$((_zt_start * 512))" = "$_zt_off" ] ||
        { zj_boot_error "target-offset-mismatch"; return 1; }
    [ "$((_zt_sectors * 512))" = "$_zt_len" ] ||
        { zj_boot_error "target-size-mismatch"; return 1; }
    _zt_actual_guid=$(target_read_guid "$_zt_dev" "$_zt_off" "$_zt_len" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    _zt_actual_serial=$(target_read_serial "$_zt_dev" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    _zt_want_guid=$(guid_norm "$_zt_want_guid")
    _zt_actual_guid=$(guid_norm "$_zt_actual_guid")
    _zt_want_serial=$(printf '%s' "$_zt_want_serial" |
        tr -d '[:space:]' | tr 'A-Z' 'a-z')
    _zt_verdict=$(identity_verdict "$_zt_want_serial" \
        "$_zt_actual_serial" "$_zt_want_guid" "$_zt_actual_guid")
    case "$_zt_verdict" in
        ok-guid|ok-guid-serial-diff|ok-serial) return 0 ;;
        *) zj_boot_error "target-identity-$_zt_verdict"; return 1 ;;
    esac
}

zj_boot_validate_plugin_hex(){
    _zv_hex=$1
    _zv_file=$2
    _zv_min=$3
    _zv_max=$4
    _zv_allow_nl=$5
    zj_boot_hex_to_file "$_zv_hex" "$_zv_file" || return 1
    _zv_size=$(zj_boot_size "$_zv_file")
    zj_boot_decimal "$_zv_size" || return 1
    [ "$_zv_size" -ge "$_zv_min" ] && [ "$_zv_size" -le "$_zv_max" ] ||
        return 1
    zj_boot_printable_file "$_zv_file" "$_zv_allow_nl"
}

zj_boot_prepare_payload(){
    _zp_dev=$1
    _zp_plugin_hex=$2
    _zp_path_hex=$3
    _zp_want_sha=$4
    _zp_plugin_file="$ZJ_BOOT_TMP/zj-boot-plugin-id"
    _zp_path_file="$ZJ_BOOT_TMP/zj-boot-payload-path"
    zj_boot_validate_plugin_hex "$_zp_plugin_hex" "$_zp_plugin_file" 3 64 0 ||
        { zj_boot_error "plugin-id-decode"; return 1; }
    _zp_plugin=$(cat "$_zp_plugin_file")
    [ "$(zj_boot_size "$_zp_plugin_file")" = "${#_zp_plugin}" ] ||
        { zj_boot_error "plugin-id-binary"; return 1; }
    case "$_zp_plugin" in
        *[!A-Za-z0-9._-]*|.|..|*. )
            zj_boot_error "plugin-id-invalid"; return 1 ;;
    esac
    zj_boot_validate_plugin_hex "$_zp_path_hex" "$_zp_path_file" 1 4096 0 ||
        { zj_boot_error "payload-path-decode"; return 1; }
    _zp_rel=$(cat "$_zp_path_file")
    [ "$(zj_boot_size "$_zp_path_file")" = "${#_zp_rel}" ] ||
        { zj_boot_error "payload-path-binary"; return 1; }
    case "$_zp_rel" in
        /*|*\\*|*:*|*[!A-Za-z0-9._/-]*)
            zj_boot_error "payload-path-invalid"; return 1 ;;
    esac
    printf '%s\n' "$_zp_rel" | tr '/' '\n' > "$ZJ_BOOT_TMP/zj-boot-path.parts"
    _zp_path_bad=0
    while IFS= read -r _zp_part || [ -n "$_zp_part" ]; do
        case "$_zp_part" in
            ''|.|..) _zp_path_bad=1 ;;
        esac
    done < "$ZJ_BOOT_TMP/zj-boot-path.parts"
    [ "$_zp_path_bad" = 0 ] ||
        { zj_boot_error "payload-path-component"; return 1; }
    if ! zj_boot_mount_rw "$_zp_dev" "$ZJ_BOOT_MNT"; then
        zj_boot_error "target-rw-mount-failed"
        return 1
    fi
    _zp_mnt=$ZJ_BOOT_MNT
    [ -n "$ZJ_BOOT_STATE_DIR_REL" ] || {
        zj_boot_error "journal-root-not-located"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    }
    _zp_state="$_zp_mnt/$ZJ_BOOT_STATE_DIR_REL"
    _zp_state_real=$(readlink -f "$_zp_state" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    _zp_journal_want=$(sha256sum "$ZJ_BOOT_TMP/zj-boot-broker.json" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" | cut -d ' ' -f 1)
    _zp_journal_now=$(sha256sum "$_zp_state/boot-broker.json" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" | cut -d ' ' -f 1)
    if [ "$_zp_state_real" != "$_zp_state" ] ||
       [ -z "$_zp_journal_want" ] ||
       [ "$_zp_journal_now" != "$_zp_journal_want" ]; then
        zj_boot_error "journal-changed-during-dispatch"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    fi
    _zp_root_rel=${ZJ_BOOT_STATE_DIR_REL%/State}
    _zp_pkg="$_zp_mnt/$_zp_root_rel/Plugins/$_zp_plugin"
    _zp_payload="$_zp_pkg/$_zp_rel"
    if [ ! -d "$_zp_pkg" ] || [ -L "$_zp_pkg" ] ||
       [ ! -f "$_zp_payload" ] || [ -L "$_zp_payload" ]; then
        zj_boot_error "payload-file-missing"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    fi
    _zp_base=$(readlink -f "$_zp_pkg" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    _zp_real=$(readlink -f "$_zp_payload" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    case "$_zp_real" in
        "$_zp_base"/*) ;;
        *) zj_boot_error "payload-path-escape"
           umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
           return 1 ;;
    esac
    _zp_size=$(zj_boot_size "$_zp_payload")
    if ! zj_boot_decimal "$_zp_size" || [ "$_zp_size" -le 0 ] ||
       [ "$_zp_size" -gt 1073741824 ]; then
        zj_boot_error "payload-size-invalid"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    fi
    _zp_actual=$(sha256sum "$_zp_payload" | cut -d ' ' -f 1)
    if [ "$_zp_actual" != "$_zp_want_sha" ]; then
        zj_boot_error "payload-sha-mismatch"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    fi
    _zp_attempt_tmp="$_zp_state/boot-attempt.json.tmp"
    _zp_attempt="$_zp_state/boot-attempt.json"
    if ! {
        printf '{\n'
        printf '  "schema": "seedre-plugin-boot-attempt-1",\n'
        printf '  "lease_id": "%s",\n' "$ZJ_BOOT_LEASE"
        printf '  "journal_sha256": "%s"\n' "$ZJ_BOOT_JOURNAL_SHA256"
        printf '}\n'
    } > "$_zp_attempt_tmp"; then
        zj_boot_error "attempt-write-failed"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    fi
    sync
    if ! mv -f "$_zp_attempt_tmp" "$_zp_attempt"; then
        rm -f "$_zp_attempt_tmp"
        zj_boot_error "attempt-publish-failed"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    fi
    sync
    if ! cp "$_zp_payload" "$ZJ_BOOT_TMP/zj-boot-plugin.cpio.gz" \
            2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        zj_boot_error "payload-copy-failed"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    fi
    _zp_copy_sha=$(sha256sum "$ZJ_BOOT_TMP/zj-boot-plugin.cpio.gz" |
        cut -d ' ' -f 1)
    if [ "$_zp_copy_sha" != "$_zp_want_sha" ]; then
        zj_boot_error "payload-copy-sha-mismatch"
        umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
        return 1
    fi
    if ! umount "$_zp_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        zj_boot_error "payload-unmount-failed"
        return 1
    fi
    return 0
}

zj_boot_dispatch_plugin(){
    _zd_journal="$ZJ_BOOT_TMP/zj-boot-broker.json"
    _zd_base="$ZJ_BOOT_TMP/zj-boot-broker.base"
    _zd_fields="$ZJ_BOOT_TMP/zj-boot-offline.fields"
    _zd_active="$ZJ_BOOT_TMP/zj-boot-active-id"
    zj_boot_verify_envelope "$_zd_journal" "$_zd_base" || return 1
    zj_boot_extract_offline "$_zd_base" "$_zd_fields" "$_zd_active"
    _zd_er=$?
    if [ "$_zd_er" -eq 3 ]; then
        say "PLUGIN_BOOT_BROKER: no active plugin lease"
        return 0
    fi
    [ "$_zd_er" -eq 0 ] || return 1
    zj_boot_validate_fields "$_zd_fields" "$_zd_active" || return 1
    if [ "$ZJ_BOOT_STATE" = "ready" ]; then
        say "PLUGIN_BOOT_BROKER: ready lease is not armed"
        return 0
    fi
    if [ "$ZJ_BOOT_STATE" = "arming" ]; then
        zj_boot_error "lease-arming-not-confirmed"
        return 1
    fi
    zj_boot_verify_target "$ZJ_BOOT_SELECTED_DEV" "$ZJ_BOOT_TARGET_HEX" || return 1
    zj_boot_prepare_payload "$ZJ_BOOT_SELECTED_DEV" \
        "$ZJ_BOOT_PLUGIN_HEX" "$ZJ_BOOT_PAYLOAD_PATH_HEX" \
        "$ZJ_BOOT_PAYLOAD_SHA" || return 1

    # switch_root can move a top-level mount onto /; a mount nested below
    # another tmpfs (the old /tmp/zj-plugin-root layout) is rejected by the
    # kernel.  Keep bootstrap files in /tmp, but put the replacement root at
    # the initramfs root.
    _zd_root="$ZJ_BOOT_NEWROOT"
    rm -rf "$_zd_root"
    mkdir -p "$_zd_root" || { zj_boot_error "newroot-mkdir"; return 1; }
    if ! mount -t tmpfs -o size=1024m tmpfs "$_zd_root" \
            2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        zj_boot_error "newroot-tmpfs-failed"
        return 1
    fi
    if ! gzip -t "$ZJ_BOOT_TMP/zj-boot-plugin.cpio.gz" \
            2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        zj_boot_error "payload-not-gzip"
        umount "$_zd_root"
        return 1
    fi
    if ! gzip -dc "$ZJ_BOOT_TMP/zj-boot-plugin.cpio.gz" |
         cpio -t > "$ZJ_BOOT_TMP/zj-boot-cpio.list" \
         2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        zj_boot_error "payload-list-failed"
        umount "$_zd_root"
        return 1
    fi
    if grep -Eq '(^|/)\.\.(/|$)|^/' "$ZJ_BOOT_TMP/zj-boot-cpio.list"; then
        zj_boot_error "payload-path-escape"
        umount "$_zd_root"
        return 1
    fi
    if ! gzip -dc "$ZJ_BOOT_TMP/zj-boot-plugin.cpio.gz" |
         ( cd "$_zd_root" && cpio -idm ) \
         2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        zj_boot_error "payload-extract-failed"
        umount "$_zd_root"
        return 1
    fi
    if [ -L "$_zd_root/init" ] || [ ! -f "$_zd_root/init" ] ||
       [ ! -x "$_zd_root/init" ]; then
        zj_boot_error "payload-init-invalid"
        umount "$_zd_root"
        return 1
    fi
    mkdir -p "$_zd_root/.seedre-boot"
    # Keep the exact armed journal in the RAM root. A business payload may
    # rewrite the Windows volume (including ProgramData); the completion
    # helper restores these bytes before publishing its terminal result.
    cp "$ZJ_BOOT_TMP/zj-boot-broker.json" \
       "$_zd_root/.seedre-boot/boot-broker.json" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" || {
        zj_boot_error "journal-backup-copy-failed"
        umount "$_zd_root"
        return 1
    }
    _zd_journal_file_sha=$(sha256sum "$ZJ_BOOT_TMP/zj-boot-broker.json" |
        cut -d ' ' -f 1)
    case "$_zd_journal_file_sha" in
        ''|*[!0-9a-f]*) zj_boot_error "journal-backup-sha"; umount "$_zd_root"; return 1 ;;
    esac
    [ "${#_zd_journal_file_sha}" = 64 ] || {
        zj_boot_error "journal-backup-sha"; umount "$_zd_root"; return 1; }
    if ! {
        printf '{\n'
        printf '  "schema": "seedre-plugin-boot-attempt-1",\n'
        printf '  "lease_id": "%s",\n' "$ZJ_BOOT_LEASE"
        printf '  "journal_sha256": "%s"\n' "$ZJ_BOOT_JOURNAL_SHA256"
        printf '}\n'
    } > "$_zd_root/.seedre-boot/boot-attempt.json"; then
        zj_boot_error "attempt-backup-write-failed"
        umount "$_zd_root"
        return 1
    fi
    cp "/zj-plugin-complete.sh" "$_zd_root/.seedre-boot/complete.sh" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" || {
        zj_boot_error "completion-helper-copy-failed"
        umount "$_zd_root"
        return 1
    }
    chmod 0755 "$_zd_root/.seedre-boot/complete.sh" || {
        zj_boot_error "completion-helper-chmod-failed"
        umount "$_zd_root"
        return 1
    }
    if ! {
        printf 'schema=seedre-plugin-job-1\n'
        printf 'lease_id=%s\n' "$ZJ_BOOT_LEASE"
        printf 'plugin_id_hex=%s\n' "$ZJ_BOOT_PLUGIN_HEX"
        printf 'plugin_version_hex=%s\n' "$ZJ_BOOT_VERSION_HEX"
        printf 'job_id_hex=%s\n' "$ZJ_BOOT_JOB_HEX"
        printf 'target_identity_hex=%s\n' "$ZJ_BOOT_TARGET_HEX"
        printf 'boot_job_schema_hex=%s\n' "$ZJ_BOOT_SCHEMA_HEX"
        printf 'payload_id_hex=%s\n' "$ZJ_BOOT_PAYLOAD_ID_HEX"
        printf 'payload_path_hex=%s\n' "$ZJ_BOOT_PAYLOAD_PATH_HEX"
        printf 'payload_sha256=%s\n' "$ZJ_BOOT_PAYLOAD_SHA"
        printf 'journal_sha256=%s\n' "$ZJ_BOOT_JOURNAL_SHA256"
        printf 'target_device=/dev/seedre-plugin-target\n'
        printf 'target_device_name=%s\n' "$ZJ_BOOT_SELECTED_NAME"
        printf 'completion_helper=/.seedre-boot/complete.sh\n'
        printf 'product_root=%s\n' "$_zp_root_rel"
    } > "$_zd_root/.seedre-boot/job.conf"; then
        zj_boot_error "job-contract-write-failed"
        umount "$_zd_root"
        return 1
    fi
    mkdir -p "$_zd_root/dev" ||
        { zj_boot_error "newroot-dev-mkdir"; umount "$_zd_root"; return 1; }
    if ! mount -t devtmpfs devtmpfs "$_zd_root/dev" \
            2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        zj_boot_error "newroot-devtmpfs-failed"
        umount "$_zd_root"
        return 1
    fi
    # The plugin initramfs has its own /dev.  Publish the previously verified
    # block device into that new mount namespace so completion can re-open the
    # exact target without receiving a numeric disk path from outside.
    ln -sf "$ZJ_BOOT_SELECTED_DEV" "$_zd_root/dev/seedre-plugin-target" || {
        zj_boot_error "target-link-failed"
        umount "$_zd_root/dev"
        umount "$_zd_root"
        return 1
    }
    export ZJENTRY=plugin
    export SEEDRE_BOOT_JOB_CONF=/.seedre-boot/job.conf
    export SEEDRE_BOOT_LEASE_ID="$ZJ_BOOT_LEASE"
    export SEEDRE_BOOT_TARGET=/dev/seedre-plugin-target
    export SEEDRE_BOOT_JOURNAL_SHA256="$ZJ_BOOT_JOURNAL_SHA256"
    export SEEDRE_BOOT_JOURNAL_FILE_SHA256="$_zd_journal_file_sha"
    export SEEDRE_BOOT_COMPLETE=/.seedre-boot/complete.sh
    export SEEDRE_BOOT_JOURNAL_BACKUP=/.seedre-boot/boot-broker.json
    export SEEDRE_BOOT_ATTEMPT_BACKUP=/.seedre-boot/boot-attempt.json
    export SEEDRE_PRODUCT_ROOT_REL="$_zp_root_rel"
    say "PLUGIN_BOOT_DISPATCH: lease=$ZJ_BOOT_LEASE device=$ZJ_BOOT_SELECTED_DEV"
    if ! mountpoint -q "$_zd_root"; then
        zj_boot_error "newroot-not-mountpoint"
        umount "$_zd_root/dev"
        umount "$_zd_root"
        return 1
    fi
    _zd_mount=$(awk -v root="$_zd_root" \
        '$2 == root { print $3 ":" $4; exit }' /proc/mounts)
    say "PLUGIN_BOOT_SWITCH_ROOT: root=$_zd_root init=/init mount=$_zd_mount"
    # switch_root must execute in PID 1.  Running it as an ordinary child fails
    # with BusyBox usage even when the replacement root is valid.  -c reopens
    # stdio on the new devtmpfs console; exec replaces this shell so PID 1 is
    # preserved through the handoff.
    exec /bin/busybox switch_root -c /dev/console "$_zd_root" /init
    zj_boot_error "switch-root-exec-failed"
}

zj_boot_dispatch(){
    ZJ_BOOT_ERROR=
    : > "$ZJ_BOOT_TMP/zj-boot-dispatch.err"
    zj_boot_locate_journal
    _zb_lrc=$?
    if [ "$_zb_lrc" -eq 3 ]; then
        say "PLUGIN_BOOT_BROKER: no journal found"
        return 0
    fi
    [ "$_zb_lrc" -eq 0 ] || return 1
    zj_boot_dispatch_plugin
}
zj_boot_hex_ok(){
    case "${1:-}" in ''|*[!0-9a-f]*) return 1 ;; esac
    [ $(( ${#1} % 2 )) -eq 0 ]
}

zj_boot_hex_to_file(){
    _zh_hex=$1
    _zh_out=$2
    zj_boot_hex_ok "$_zh_hex" || return 1
    awk -v h="$_zh_hex" '
        function hv(c){ return index("0123456789abcdef", c) - 1 }
        BEGIN {
            for (i = 1; i <= length(h); i += 2) {
                n = hv(substr(h, i, 1)) * 16 + hv(substr(h, i + 1, 1))
                if (n < 0 || n > 255) exit 2
                printf "%c", n
            }
        }' > "$_zh_out" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
}

zj_boot_printable_file(){
    _zpf_allow_nl=${2:-0}
    od -An -tu1 -v "$1" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" |
        awk -v nl="$_zpf_allow_nl" '
            {
                for (i = 1; i <= NF; i++) {
                    b = $i + 0
                    if (b == 10 && (nl == 1 || nl == 2)) continue
                    if (nl == 2) {
                        if (b >= 32 && b != 127) continue
                        exit 1
                    }
                    if (b < 32 || b > 126) exit 1
                }
            }'
}

zj_boot_field(){
    sed -n "s/^$2=//p" "$1" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
}

zj_boot_mount_ro(){
    _zm_dev=$1
    _zm_mnt=$2
    _zm_fs=$(timeout 20 blkid -s TYPE -o value "$_zm_dev" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    [ "$_zm_fs" = "ntfs" ] || return 1
    timeout 60 mount -t ntfs3 -o ro "$_zm_dev" "$_zm_mnt" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" && return 0
    timeout 60 ntfs-3g -o ro,force "$_zm_dev" "$_zm_mnt" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
}

zj_boot_mount_rw(){
    _zmr_dev=$1
    _zmr_mnt=$2
    # 普通桌面会直接断电，NTFS 的 dirty/日志标志可能来不及清掉。
    # 先按正常方式挂载，失败后依次使用 ntfs3 强制恢复和 FUSE 强制恢复；
    # 每次之间都显式卸载可能残留的半挂载，全部失败时调用方停写。
    if timeout 60 mount -t ntfs3 -o rw "$_zmr_dev" "$_zmr_mnt" \
            2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        return 0
    fi
    umount "$_zmr_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" || true
    say "PLUGIN_BOOT_MOUNT_FALLBACK:ntfs3-rw-force"
    if timeout 60 mount -t ntfs3 -o rw,force "$_zmr_dev" "$_zmr_mnt" \
            2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        return 0
    fi
    umount "$_zmr_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" || true
    say "PLUGIN_BOOT_MOUNT_FALLBACK:ntfs-3g-force"
    timeout 60 ntfs-3g -o force "$_zmr_dev" "$_zmr_mnt" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" && return 0
    return 1
}

zj_boot_probe_journal_rel(){
    _zpj_mnt=$1
    _zpj_kind=$2
    _zpj_rel=$3
    _zpj_cand="$_zpj_mnt/$_zpj_rel"
    ZJ_BOOT_PROBE_STAGE=
    if [ -L "$_zpj_cand" ]; then
        ZJ_BOOT_ERROR=journal-is-link
        return 1
    fi
    if [ ! -e "$_zpj_cand" ]; then
        ZJ_BOOT_ERROR=
        return 3
    fi
    if [ ! -f "$_zpj_cand" ]; then
        ZJ_BOOT_ERROR=journal-not-regular
        return 1
    fi
    _zpj_real=$(readlink -f "$_zpj_cand" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    case "$_zpj_real" in
        "$_zpj_mnt"/*) ;;
        *) ZJ_BOOT_ERROR=journal-path-escape; return 1 ;;
    esac
    _zpj_size=$(zj_boot_size "$_zpj_cand")
    if ! zj_boot_decimal "$_zpj_size" ||
       [ "$_zpj_size" -lt 2 ] || [ "$_zpj_size" -gt 1048576 ]; then
        ZJ_BOOT_ERROR=journal-size-invalid
        return 1
    fi
    ZJ_BOOT_PROBE_STAGE="$ZJ_BOOT_TMP/zj-boot-journal-$_zpj_kind.json"
    if ! cp "$_zpj_cand" "$ZJ_BOOT_PROBE_STAGE" \
            2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        ZJ_BOOT_ERROR=journal-copy-failed
        return 1
    fi
    ZJ_BOOT_PROBE_STATE=${_zpj_cand#$_zpj_mnt/}
    ZJ_BOOT_PROBE_STATE=${ZJ_BOOT_PROBE_STATE%/boot-broker.json}
    return 0
}

# Probe one exact journal location across all partitions. The canonical
# Program Files path is checked in its own pass: a legacy D:\SeedRecoverEasy copy
# must not win, block discovery, or make a valid new lease ambiguous.
zj_boot_probe_journal_kind(){
    _zpk_kind=$1
    _zpk_rel=$2
    ZJ_BOOT_FOUND_COUNT=0
    ZJ_BOOT_FOUND_DEV=
    ZJ_BOOT_FOUND_NAME=
    ZJ_BOOT_FOUND_STATE=
    for _zpk_dev in $(list_parts); do
        _zpk_mnt=$ZJ_BOOT_MNT
        if ! zj_boot_mount_ro "$_zpk_dev" "$_zpk_mnt"; then
            continue
        fi
        zj_boot_probe_journal_rel "$_zpk_mnt" "$_zpk_kind" "$_zpk_rel"
        _zpk_rc=$?
        if [ "$_zpk_rc" -eq 0 ]; then
            ZJ_BOOT_FOUND_COUNT=$((ZJ_BOOT_FOUND_COUNT + 1))
            ZJ_BOOT_FOUND_DEV=$_zpk_dev
            ZJ_BOOT_FOUND_NAME=${_zpk_dev##*/}
            ZJ_BOOT_FOUND_STATE=$ZJ_BOOT_PROBE_STATE
        elif [ "$_zpk_rc" -ne 3 ]; then
            _zpk_err=${ZJ_BOOT_ERROR:-journal-invalid}
            umount "$_zpk_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" || true
            zj_boot_error "$_zpk_err"
            return 1
        fi
        if ! umount "$_zpk_mnt" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
            zj_boot_error "discovery-unmount-failed"
            return 1
        fi
    done
    return 0
}

zj_boot_locate_journal(){
    ZJ_BOOT_SELECTED_DEV=
    ZJ_BOOT_SELECTED_NAME=
    ZJ_BOOT_ROOT_REL=
    ZJ_BOOT_STATE_DIR_REL=
    _zl_journal="$ZJ_BOOT_TMP/zj-boot-broker.json"
    rm -f "$_zl_journal"
    mkdir -p "$ZJ_BOOT_MNT" || { zj_boot_error "mountpoint-failed"; return 1; }

    zj_boot_probe_journal_kind canonical \
        "Program Files/SeedRecoverEasy/State/boot-broker.json" || return 1
    if [ "$ZJ_BOOT_FOUND_COUNT" -gt 1 ]; then
        zj_boot_error "multiple-boot-journals"; return 1
    fi
    if [ "$ZJ_BOOT_FOUND_COUNT" -eq 1 ]; then
        cp "$ZJ_BOOT_TMP/zj-boot-journal-canonical.json" "$_zl_journal" || {
            zj_boot_error "journal-copy-failed"; return 1;
        }
        ZJ_BOOT_SELECTED_DEV=$ZJ_BOOT_FOUND_DEV
        ZJ_BOOT_SELECTED_NAME=$ZJ_BOOT_FOUND_NAME
        ZJ_BOOT_STATE_DIR_REL=$ZJ_BOOT_FOUND_STATE
    else
        zj_boot_probe_journal_kind legacy "SeedRecoverEasy/State/boot-broker.json" || {
            # No canonical journal exists, so a damaged legacy journal is the
            # authoritative discovery result and must fail closed.
            return 1
        }
        if [ "$ZJ_BOOT_FOUND_COUNT" -gt 1 ]; then
            zj_boot_error "multiple-boot-journals"; return 1
        fi
        [ "$ZJ_BOOT_FOUND_COUNT" -eq 1 ] || return 3
        cp "$ZJ_BOOT_TMP/zj-boot-journal-legacy.json" "$_zl_journal" || {
            zj_boot_error "journal-copy-failed"; return 1;
        }
        ZJ_BOOT_SELECTED_DEV=$ZJ_BOOT_FOUND_DEV
        ZJ_BOOT_SELECTED_NAME=$ZJ_BOOT_FOUND_NAME
        ZJ_BOOT_STATE_DIR_REL=$ZJ_BOOT_FOUND_STATE
    fi
    ZJ_BOOT_ROOT_REL=${ZJ_BOOT_STATE_DIR_REL%/State}
    return 0
}

zj_boot_verify_envelope(){
    _ze_file=$1
    _ze_base=$2
    _ze_size=$(zj_boot_size "$_ze_file")
    _ze_lines=$(wc -l < "$_ze_file" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" |
        tr -d ' \r\n')
    if ! zj_boot_decimal "$_ze_size" || [ "$_ze_size" -lt 32 ] ||
       [ "$_ze_size" -gt 1048576 ] || [ "$_ze_lines" != 1 ]; then
        zj_boot_error "journal-envelope-shape"
        return 1
    fi
    _ze_digest=$(sed -n \
        's/.*,"file_sha256":"\([0-9a-f]\{64\}\)"}$/\1/p' "$_ze_file" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err")
    if [ "${#_ze_digest}" -ne 64 ]; then
        zj_boot_error "journal-sha-field-missing"
        return 1
    fi
    {
        sed 's/,"file_sha256":"[0-9a-f]\{64\}"}$//' "$_ze_file" |
            tr -d '\n'
        printf '}'
    } > "$_ze_base" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" || {
            zj_boot_error "journal-base-write-failed"
            return 1
        }
    if [ "$(head -c 1 "$_ze_base")" != "{" ] ||
       [ "$(tail -c 1 "$_ze_base")" != "}" ]; then
        zj_boot_error "journal-base-not-object"
        return 1
    fi
    _ze_actual=$(sha256sum "$_ze_base" | cut -d ' ' -f 1)
    if [ "$_ze_actual" != "$_ze_digest" ]; then
        zj_boot_error "journal-sha-mismatch"
        return 1
    fi
    ZJ_BOOT_JOURNAL_SHA256=$_ze_digest
    return 0
}
zj_boot_extract_offline(){
    _xo_base=$1
    _xo_fields=$2
    _xo_active_file=$3
    if grep -q '^{"offline":null,' "$_xo_base" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
        return 3
    fi
    _xo_obj="$ZJ_BOOT_TMP/zj-boot-offline.obj"
    _xo_parts="$ZJ_BOOT_TMP/zj-boot-offline.parts"
    : > "$_xo_fields"
    sed -n 's/^{"offline":{\([^{}]*\)},.*/\1/p' "$_xo_base" > "$_xo_obj" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
    if [ ! -s "$_xo_obj" ]; then
        zj_boot_error "offline-projection-missing"
        return 1
    fi
    tr ',' '\n' < "$_xo_obj" > "$_xo_parts"
    _xo_bad=0
    while IFS= read -r _xo_item || [ -n "$_xo_item" ]; do
        case "$_xo_item" in
            *:*) _xo_key=${_xo_item%%:*}; _xo_val=${_xo_item#*:} ;;
            *) _xo_bad=1; break ;;
        esac
        case "$_xo_key" in
            '"lease_id"'|'"state"'|'"plugin_owned"'|'"plugin_id_hex"'|\
            '"plugin_version_hex"'|'"job_id_hex"'|'"target_identity_hex"'|\
            '"boot_job_schema_hex"'|'"payload_id_hex"'|\
            '"payload_path_hex"'|'"payload_sha256"')
                _xo_key=${_xo_key#\"}; _xo_key=${_xo_key%\"} ;;
            *) _xo_bad=1; break ;;
        esac
        case "$_xo_val" in
            \"*\")
                _xo_val=${_xo_val#\"}; _xo_val=${_xo_val%\"}
                case "$_xo_val" in *\"*|*\\*) _xo_bad=1; break ;; esac
                ;;
            true|false) ;;
            *) _xo_bad=1; break ;;
        esac
        if grep -q "^$_xo_key=" "$_xo_fields" \
            2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"; then
            _xo_bad=1
            break
        fi
        printf '%s=%s\n' "$_xo_key" "$_xo_val" >> "$_xo_fields"
    done < "$_xo_parts"
    if [ "$_xo_bad" != 0 ] ||
       [ "$(wc -l < "$_xo_fields" 2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err" |
           tr -d ' \r\n')" != 11 ]; then
        zj_boot_error "offline-projection-invalid"
        return 1
    fi
    sed -n \
        's/^{"offline":{[^{}]*},"active_id":"\([^"]*\)".*/\1/p' \
        "$_xo_base" > "$_xo_active_file" \
        2>>"$ZJ_BOOT_TMP/zj-boot-dispatch.err"
    if [ ! -s "$_xo_active_file" ]; then
        zj_boot_error "active-id-missing"
        return 1
    fi
    return 0
}

zj_boot_validate_fields(){
    _zf_fields=$1
    _zf_active_file=$2
    ZJ_BOOT_LEASE=$(zj_boot_field "$_zf_fields" lease_id)
    ZJ_BOOT_STATE=$(zj_boot_field "$_zf_fields" state)
    ZJ_BOOT_OWNED=$(zj_boot_field "$_zf_fields" plugin_owned)
    ZJ_BOOT_PLUGIN_HEX=$(zj_boot_field "$_zf_fields" plugin_id_hex)
    ZJ_BOOT_VERSION_HEX=$(zj_boot_field "$_zf_fields" plugin_version_hex)
    ZJ_BOOT_JOB_HEX=$(zj_boot_field "$_zf_fields" job_id_hex)
    ZJ_BOOT_TARGET_HEX=$(zj_boot_field "$_zf_fields" target_identity_hex)
    ZJ_BOOT_SCHEMA_HEX=$(zj_boot_field "$_zf_fields" boot_job_schema_hex)
    ZJ_BOOT_PAYLOAD_ID_HEX=$(zj_boot_field "$_zf_fields" payload_id_hex)
    ZJ_BOOT_PAYLOAD_PATH_HEX=$(zj_boot_field "$_zf_fields" payload_path_hex)
    ZJ_BOOT_PAYLOAD_SHA=$(zj_boot_field "$_zf_fields" payload_sha256)
    [ "$ZJ_BOOT_LEASE" = "$(cat "$_zf_active_file")" ] ||
        { zj_boot_error "active-id-mismatch"; return 1; }
    case "$ZJ_BOOT_LEASE" in
        boot-lease-*) _zf_serial=${ZJ_BOOT_LEASE#boot-lease-}
            zj_boot_decimal "$_zf_serial" ||
                { zj_boot_error "lease-id-invalid"; return 1; } ;;
        *) zj_boot_error "lease-id-invalid"; return 1 ;;
    esac
    [ "$ZJ_BOOT_OWNED" = true ] ||
        { zj_boot_error "projection-not-plugin-owned"; return 1; }
    case "$ZJ_BOOT_STATE" in
        ready|arming|armed) ;;
        *) zj_boot_error "lease-state-invalid"; return 1 ;;
    esac
    zj_boot_hex_ok "$ZJ_BOOT_PLUGIN_HEX" &&
    zj_boot_hex_ok "$ZJ_BOOT_VERSION_HEX" &&
    zj_boot_hex_ok "$ZJ_BOOT_JOB_HEX" &&
    zj_boot_hex_ok "$ZJ_BOOT_TARGET_HEX" &&
    zj_boot_hex_ok "$ZJ_BOOT_SCHEMA_HEX" &&
    zj_boot_hex_ok "$ZJ_BOOT_PAYLOAD_ID_HEX" &&
    zj_boot_hex_ok "$ZJ_BOOT_PAYLOAD_PATH_HEX" ||
        { zj_boot_error "projection-hex-invalid"; return 1; }
    case "$ZJ_BOOT_PAYLOAD_SHA" in
        ''|*[!0-9a-f]*) zj_boot_error "payload-sha-invalid"; return 1 ;;
    esac
    [ "${#ZJ_BOOT_PAYLOAD_SHA}" -eq 64 ] ||
        { zj_boot_error "payload-sha-invalid"; return 1; }
    return 0
}
