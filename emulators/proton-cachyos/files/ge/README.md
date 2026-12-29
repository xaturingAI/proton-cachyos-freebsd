# Patches from GE-Proton (Hearth PLAN 91)

Source: https://github.com/GloriousEggroll/proton-ge-custom, tag
`GE-Proton11-20`, commit 328521370a8b98e5771add055d36ce598b2e3f41
(2026-12-25). Authors and descriptions are in each patch. These patch
Wine, so they are under Wine's license (LGPL 2.1 or later); GE-Proton's
own files carry Valve's BSD license (see that repository's LICENSE).
Thanks to GloriousEggroll and the GE-Proton contributors.

Applied by the port's post-patch step, in this order (the number is GE's
order in `patches/protonprep-valve-staging.sh`), after our FreeBSD
patches, with `patch -p1 -N`.

How the set was chosen (tools in ~/src/port49/tools, PLAN 91): every Wine
patch GE applies (1123), tried in GE's order against wine-cachyos
cachyos-11.0-20261204-proton plus our FreeBSD patches:
154 already in CachyOS, 348 applied, 621 conflicted. Kept: the ones that
applied cleanly, minus every member of a series that also had
conflicts (ge-video-rework, proton-ds5-haptic, em-fixups, wine-wayland,
wineland-child-rendering: a half-applied series is worse than none) and
8 single patches that depend on those series. Dropped (owner policy: report A/B/C/D, see PLAN 91): 0067 decouple-wineopenxr
(OpenXR/VR; needs GE's separate wineopenxr sources and a VR runtime FreeBSD lacks;
file kept in dropped/). 0016 comctl32_animate_avi-cleanup-dead-variable and 0017
windowscodecs-TIFF_Support-Werror-fixup: GE-only warning cleanups that delete variables
CachyOS's code still uses (compile errors); no function lost.
0139 win32u-keep-window-surface-padding-out-of-the-scaled-border: needs the
`contents` rect of struct scaled_surface from GE's scaling/Wayland series (left out:
conflicts); cosmetic (garbage in a pillarbox bar). Revisit with that series.
0116 win32u-skip-vksetlatencysleepmodenv-for-managed-swapchains: follow-up to GE's
managed-swapchain support (struct swapchain `managed`), not in CachyOS; fixes an ARC
Raiders unfocused-window crash with Reflex. Candidate for our own version (v50).
0143 win32u-winex11-draw-the-child-windows-of-exclusive-fullscreen-gl-windows-scaled
and 0157 win32u-winex11-dont-keep-the-surface-of-exclusive-fullscreen-windows-for-children-
with-client-surfaces: need client_surface content_rect / x11drv_client_surface opengl from
GE's scaling series (left out); fullscreen GL child-window scaling (Star Wars Galactic
Battlegrounds, Return to Krondor). Revisit with that series. 0158
win32u-dont-keep-the-surface-of-exclusive-fullscreen-windows-covered-by-a-child: follow-up of
0157 in the same function (Global VR frontends white window).
0113 winemidisynth: its configure.ac context included
0067's wineopenxr line; that context line removed (no other change).
Left out on purpose:
`proton/wine_host_block_envvar.patch` (blocks anti-cheat hosts; we do not
bypass anti-cheat). Already covered by our own patches: GE's
`eac_60101_timeout.patch` (our pid file, PLAN 79) and
`server-dont-touch-freed-handle-table` (patch-server_handle.c).

Conflicting GE patches worth porting by hand later: ACE anti-cheat
(ace-driverentry-kernel-return-address, ace-wineboot-start-samss-service),
secur32 schannel incomplete-record fix, the DualSense/Switch Pro series,
the Wayland series.

## Patches

- 0001-0001-win32k.sys-Add-stub-driver.patch
- 0002-0002-dxgkrnl.sys-Add-stub-driver.patch
- 0003-0003-dxgmms1.sys-Add-stub-driver.patch
- 0004-0004-programs-winedevice-Load-some-common-drivers-and-fix.patch
- 0005-0001-kernel32-Always-start-debugger-on-WinSta0.patch
- 0006-0001-winex11-Fix-handling-of-window-attributes-for-WS_EX_.patch
- 0007-0001-winex11.drv-handle-missing-thread-data-in-X11DRV_get_ic.patch
- 0008-0002-winex11-Always-create-the-HKCU-configuration-registr.patch
- 0009-0003-winex11-Write-supported-keyboard-layout-list-in-regi.patch
- 0010-0004-winecfg-Add-a-keyboard-layout-selection-config-optio.patch
- 0011-0005-winex11-Use-the-user-configured-keyboard-layout-if-a.patch
- 0012-0006-winecfg-Add-a-keyboard-scancode-detection-toggle-opt.patch
- 0013-0007-winex11-Use-scancode-high-bit-to-set-KEYEVENTF_EXTEN.patch
- 0014-0008-winex11-Support-fixed-X11-keycode-to-scancode-conver.patch
- 0015-0009-winex11-Disable-keyboard-scancode-auto-detection-by-.patch
- 0018-assettocorsa-hud.patch
- 0019-vgsoh.patch
- 0020-silence-starcitizen-unsupported-os.patch
- 0021-layered-overlay-wine.patch
- 0022-layered-overlay-direct-present.patch
- 0023-maplestory-kernelbase-charprev-null.patch
- 0024-maplestory-spi-stickykeys-filterkeys.patch
- 0025-ai-limit-dx12-compute-shader-fallback.patch
- 0026-max-payne-cpu-detection.patch
- 0027-return-to-krondor-text-bitmap-readback.patch
- 0028-wow-sapi-voice-events.patch
- 0029-wow-sapi-xml-bookmarks.patch
- 0030-wow-protontts-bookmarks-and-silence.patch
- 0031-0001-qcap-fix-Smart-Tee-preview-allocator-and-RGB32-negot.patch
- 0032-0002-qcap-fix-wow64-media-type-marshaling-in-v4l-backend.patch
- 0033-urlmon-pump-thread-user-messages-during-synchronous-bind.patch
- 0034-wineboot-create-sqm-machine-id.patch
- 0035-crypt32-pfx-record-machine-keyset-in-prov-info.patch
- 0036-crypt32-pfx-use-the-container-key-spec.patch
- 0037-crypt32-reject-ncrypt-only-private-keys.patch
- 0038-crypt32-dont-close-the-certificate-file-twice.patch
- 0039-ntdll-use-coarse-monotonic-clock-for-bo3.patch
- 0040-ntdll-avoid-cpus-with-an-unsynced-tsc-for-call-of-duty.patch
- 0041-0001-crypt32-support-sha256-certificate-properties.patch
- 0042-d2d1-register-tint-effect.patch
- 0043-version-GetFileVersionInfoByHandle-stub.patch
- 0044-kernelbase-version-info-read-native-file-for-builtin.patch
- 0045-ws2_32-validate-connect-address.patch
- 0046-kernel32-refresh-power-status-asynchronously.patch
- 0047-secur32-fallback-without-no-shuffle-extensions.patch
- 0048-wined3d-preserve-runtime-opengl-gpu-description.patch
- 0049-winex11-use-x11-drawables-for-steam-opengl-overlay.patch
- 0050-winex11-keep-forza-background-windows-unmapped-on-wlroots.patch
- 0051-winex11-handle-unsupported-minimization-on-satellite.patch
- 0052-winex11-bound-pointer-grab-wait.patch
- 0053-server-clip-off-desktop-minimized-window-paint.patch
- 0054-win32u-share-selected-cursors-across-processes.patch
- 0055-win32u-share-resource-cursors-at-creation.patch
- 0056-ntdll-retry-native-view-allocation-with-effective-range.patch
- 0057-ntdll-keep-nvidia-dlss-address-range-free.patch
- 0058-ntdll-remove-redundant-packed-split-lock.patch
- 0059-ntdll-block-apcs-until-process-exit-state-is-set.patch
- 0060-ntdll-prefer-native-version-resource-heuristics.patch
- 0061-ntdll-keep-builtin-amd-ags-ahead-of-version-heuristic.patch
- 0062-ole32-clipboard-stale-handle-1-tests.patch
- 0063-unity_crash_hotfix.patch
- 0064-0001-ntdll-Ask-the-kernel-for-the-thread-ID-on-Linux.patch
- 0065-0002-loader-Do-not-warn-when-the-interpreter-has-no-_r_de.patch
- 0066-0009-HACK-kernel32-Spoof-GetProcAddress-of-KiUserApcDispa.patch
- 0068-0001-server-Dynamically-relocate-.exes-by-default-too.patch
- 0069-0002-ntdll-allow-disabling-executable-ASLR.patch
- 0070-server-relocate-dlls-without-relocation-table.patch
- 0071-0001-win32u-Implement-NtGdiDdDDIQueryAdapterInfo-cases.patch
- 0072-build_failure_prevention-add-nls.patch
- 0073-wine-cmd-time.patch
- 0074-0003-HACK-ntdll-redirect-streamline-dlls-for-upgrade.patch
- 0075-fsr4-model-select.patch
- 0076-fsr4-report-windows-11-to-the-frame-generation-provider.patch
- 0077-0001-ntdll-Read-QueryPerformanceCounter-from-the-TSC-in-us.patch
- 0078-0002-ntdll-Only-read-the-kernel-clocksource-for-QPC-at-start-up.patch
- 0079-0001-ntdll-Implement-IOCTL_SERIAL_GET_DTRRTS-for-serial-dev.patch
- 0080-winebus-repeat-late-bluetooth-sony-reports.patch
- 0081-ntdll-srwlock-skip-needless-shared-release-wake.patch
- 0082-ntdll-heap-reuse-free-blocks-of-partially-used-lfh-groups.patch
- 0083-ntdll-take-in-flight-alert-when-wait-on-address-times-out.patch
- 0084-ntdll-tests-wait-on-address-wake-racing-timeout.patch
- 0085-ntdll-run-purple-agent-in-new-wow64-mode.patch
- 0086-cmd-make-choice-timeout-work-on-console-input.patch
- 0087-win32u-report-b8g8r8a8-unorm-surface-format-first.patch
- 0088-winewayland-advertise-openvr-openxr-device-extensions.patch
- 0089-rtworkq-dont-hold-queues-section-during-system-queue-shutdown.patch
- 0090-win32u-defer-nvidia-wayland-host-instance-destroy.patch
- 0091-server-keep-owned-ntsync-mutex-until-owner-releases-or-dies.patch
- 0092-kernel32-tests-abandon-mutex-acquired-after-close.patch
- 0093-0001-winebth.sys-bluetoothapis-windows.devices.bluetooth-.patch
- 0094-0002-windows.devices.radios-Return-Bluetooth-radios-from-.patch
- 0095-0003-windows.devices.bluetooth-Add-BluetoothUuidHelper.patch
- 0096-0004-wintypes-Add-DataReader-and-implement-the-DataWriter.patch
- 0097-0005-windows.devices.bluetooth-Connect-when-GattSession.M.patch
- 0098-0006-windows.devices.bluetooth-Wait-for-GATT-service-devi.patch
- 0099-0007-windows.devices.bluetooth-Retry-GATT-connection-fast.patch
- 0100-0008-ntoskrnl.exe-Drop-pending-relation-updates-for-remov.patch
- 0101-0009-winebth.sys-Define-WIN32_NO_STATUS-after-including-n.patch
- 0102-ntdll-free-teb-and-stacks-of-killed-threads.patch
- 0103-kernel32-tests-killed-thread-stack-freed.patch
- 0104-server-keep-request-status-when-dropping-stale-fd.patch
- 0105-ntdll-dont-queue-a-killed-thread-twice.patch
- 0106-winewayland-bind-xdg-decoration-manager-version-1.patch
- 0107-xinput-dont-wait-for-update-thread-under-loader-lock.patch
- 0108-xinput-avoid-blocking-on-stale-read-event.patch
- 0109-d3dx-cur-ico-loading-for-le-mans-ultimate.patch
- 0110-d3dx-cur-ico-bounds-and-cursor-alpha-for-le-mans-ultimate.patch
- 0111-bcrypt-kdf-secret-append-for-le-mans-ultimate.patch
- 0112-dinput-find-hotplugged-devices-for-le-mans-ultimate.patch
- 0113-winemidisynth-add-software-synth-for-midi-output.patch
- 0114-winex11-no-xim-windows-dead-keys.patch
- 0115-win32u-dont-send-wm-inputlangchange-for-an-unchanged-layout.patch
- 0117-kernelbase-ntdll-list-upgraded-streamline-plugins-the-game-does-not-ship.patch
- 0118-ddraw-max-game-ticks.patch
- 0119-winex11-cursor-scale.patch
- 0120-wintrust-implement-cryptsipverifyindirectdata.patch
- 0121-wintrust-record-rfc3161-timestamps.patch
- 0122-kernel32-write-profile-string-a-allow-values-over-32k.patch
- 0123-winex11-read-the-direct-layered-overlay-shape-from-the-toplevel-pixmap.patch
- 0124-user32-cache-accelerator-tables.patch
- 0125-kernelbase-read-own-loader-list-directly-through-real-process-handles.patch
- 0126-winewayland-recreate-the-toplevel-role-when-adding-server-side-decorations.patch
- 0127-win32u-dont-count-not-external-fonts-as-external-font-duplicates.patch
- 0128-kernel32-profile-empty-section-name.patch
- 0129-nsiproxy-notify-link-and-route-changes.patch
- 0130-wininet-cache-connectivity-until-network-state-changes.patch
- 0131-wmvcore-add-a-stub-for-the-undocumented-reader-secure-channel-interface.patch
- 0132-kernelbase-implement-checktokenmembershipex.patch
- 0133-kernelbase-optionally-hide-wine-exports-from-the-gameinput-redistributable.patch
- 0134-hidclass-set-the-hid-device-interface-properties.patch
- 0135-hid-fill-the-reserved-notrange-fields-of-button-and-value-caps.patch
- 0136-cfgmgr32-return-the-full-device-instance-id-for-devnodes.patch
- 0137-cfgmgr32-implement-devpkey-name-for-devnodes.patch
- 0138-winewayland-start-toplevels-at-the-output-scale.patch
- 0140-winex11-handle-the-steam-overlay-in-games-without-the-steam-api.patch
- 0141-wined3d-present-the-front-buffer-again-while-the-x11-steam-overlay-is-open.patch
- 0142-wined3d-defer-the-activation-of-minimized-device-windows.patch
- 0144-dinput-report-input-lost-for-devices-unacquired-by-focus-loss.patch
- 0145-ddraw-clip-the-cursor-again-when-an-exclusive-window-is-activated.patch
- 0146-win32u-defer-clipcursor-while-the-desktop-is-foreground.patch
- 0147-winex11-keep-the-clipping-window-inside-a-toplevel.patch
- 0148-win32u-keep-cursor-positions-inside-their-monitor.patch
- 0149-server-dont-send-wm-mousemove-for-relative-moves-against-the-clip.patch
- 0150-winewayland-restore-compositor-maximized-windows-that-cant-be-maximized.patch
- 0151-ntdll-optionally-continue-after-the-thread-name-exception.patch
- 0152-mciavi32-dont-resize-window-if-width-height-are-zero.patch
- 0153-ntdll-load-dlls-from-proton-preload-dlls.patch
- 0154-winewayland-withdraw-the-dispatcher-read-when-its-thread-is-killed.patch
- 0155-ntdll-dont-report-wine-install-files-as-read-only.patch
- 0156-kernel32-keep-the-2gb-ram-limit-of-globalmemorystatus-with-forced-large-address-awareness.patch
- 0159-win32u-fshack-leave-the-applications-mutable-format-out-of-the-host-swapchain.patch
- 0160-dinput-map-user-offsets-for-effect-parameters.patch
- 0161-shell32-autocomplete-take-return-and-escape-in-dialogs.patch
- 0162-comdlg32-suggest-file-names-from-the-current-folder.patch
- 0163-ntdll-recognize-int3-traps-the-kernel-sends-without-a-trap-number.patch
- 0164-server-keep-the-session-of-a-process-that-is-granted-an-admin-token.patch
- 0165-plugplay-tell-the-console-session-that-devices-changed.patch
- 0166-ntoskrnl-handle-device-relation-updates-in-the-order-they-were-requested.patch
- 0167-wbemprox-leave-removed-devices-out-of-win32-pnpentity.patch
- 0168-wininet-keep-cookies-that-only-have-max-age.patch
- 0169-winex11-minimize-and-restore-windows-on-wlroots-the-way-its-window-manager-does.patch
- 0170-win32u-crop-window-surfaces-to-the-screen-in-raw-coordinates.patch
- 0171-opengl32-release-the-current-context-of-an-exiting-thread.patch
- 0172-shell32-keep-view-mode-on-explorerbrowser-navigate.patch
- 0173-comdlg32-send-toolbar-control-messages-to-toolbar.patch
- 0174-shell32-fix-background-menu-and-remember-folder-sort.patch
- 0175-ntdll-connect-again-when-an-exiting-server-resets-the-connection.patch
- 0176-winex11-sync-lock-toggles-on-keymapnotify.patch
- 0177-ntdll-single-pass-reparse-lookup.patch
- 0178-shell32-fix-do-new-folder-error-handling.patch
- 0179-comdlg32-itemdlg-address-box-and-toolbar.patch
- 0180-comdlg32-fix-file-dialog-helper-crashes-and-leaks.patch
- 0181-comdlg32-return-the-folder-chosen-in-a-pick-folders-dialog.patch
- 0182-winex11-take-the-x-focus-again-when-wlroots-left-it-on-the-window.patch
- 0183-win32u-dont-hold-the-user-lock-while-drawing-an-icon.patch
- 0184-win32u-dont-call-the-ime-driver-with-the-user-lock-held.patch
- 0185-winewayland-dont-look-up-monitors-with-the-output-mutex-held.patch
- 0186-server-dont-walk-the-window-list-from-a-window-that-isnt-in-it.patch
- 0187-winewayland-release-keys-that-arent-held-any-more-when-a-window-gets-the-focus.patch
- 0188-server-dont-leak-the-unix-name-of-opened-files.patch
- 0189-0001-crypt32-Implement-CRYPT_STRING_HEX-in-CryptBinaryToS.patch
- 0190-0002-imagehlp-Build-the-ImageGetDigestStream-stream-like-.patch
- 0191-0003-msi-Register-class-info-in-the-registry-view-of-each.patch
- 0192-ntdll-avoid-an-overflow-in-the-microsecs-time-stamps.patch
- 0193-server-ntdll-implement-named-pipe-metadata-queries.patch
- 0194-wined3d-use-a-message-only-window-as-the-backup-window.patch
