/* SPDX-License-Identifier: MIT */
/*
 * AppleMcaAudio jack layer: the CS42L84 on i2c2, its reset line on pinctrl_nub
 * pin 8, headset detection, and the mono headset-microphone capture stream on
 * MCA cluster 2 receive unit B / ADMAC channel 11.
 *
 * Register content comes from AppleCs42l84Core, which is host-tested and whose
 * auditor refuses any write that would power or unmute the headphone output.
 * This file only sequences transfers and reads state back.
 *
 * ==========================================================================
 *                        TWO PIN CONTROLLERS, ONE PIN 8
 * ==========================================================================
 * The codec's reset line is pinctrl_NUB pin 8 -- a J414s-specific override; the
 * J314 used nub pin 4, and the speaker shutdown line is pinctrl_AP pin 57.
 * pinctrl_ap also has a pin 8, and driving it would toggle an unrelated signal
 * with no error anywhere.  Every GPIO call here names its block explicitly.
 *
 * ==========================================================================
 *                             NO INTERRUPT
 * ==========================================================================
 * The codec's interrupt is pinctrl_ap pin 59, level-low, which reaches the AIC
 * through a pinctrl group line (458..464) rather than a line of its own.  This
 * driver does not connect it: jack state is polled from the capture timer,
 * because the whole point of the polled design is that first light does not
 * depend on interrupt plumbing that does not exist yet.  Plug detection is
 * debounced in the codec (500 ms rise / 125 ms fall on tip), so polling at the
 * capture cadence loses nothing a human would notice.
 */

#include "AppleMcaAudio.h"

#define NTASI_MCA_JACK_I2C_RETRIES 3u

static PVOID AppleMcaJackBus(PNTASI_MCA_ADAPTER Adapter)
{
    return Adapter->Mapped[NTASI_MCA_RES_I2C2];
}

static ULONG AppleMcaJackResetPin(PNTASI_MCA_ADAPTER Adapter)
{
    if (Adapter->IsT6000) {
        return NTASI_MCA_T6000_GPIO_NUB_JACK_RESET;
    }
    return Adapter->IsT6030 ? NTASI_MCA_T6030_GPIO_NUB_JACK_RESET
                            : NTASI_MCA_GPIO_NUB_JACK_RESET;
}

static NTSTATUS AppleMcaJackRunScript(PNTASI_MCA_ADAPTER Adapter,
                                      const struct ntasi_cs42l84_write *writes,
                                      size_t count)
{
    PVOID bus = AppleMcaJackBus(Adapter);
    size_t i;

    if (bus == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    /*
     * Audit before a single byte goes on the wire.  The builders cannot emit a
     * forbidden write, so this is here to catch a future edit that bypasses
     * them -- the same posture AppleMcaAmp.c takes with the TAS2764 clamps.
     */
    if (ntasi_cs42l84_audit_script(writes, count) != NTASI_CS42L84_OK) {
        return STATUS_CONTENT_BLOCKED;
    }

    for (i = 0; i < count; i++) {
        UCHAR value = writes[i].value;
        NTSTATUS status;

        if (writes[i].mask != 0xFFu) {
            UCHAR current = 0;

            status = AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                          writes[i].reg, &current, 1u);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            value = (UCHAR)((current & ~writes[i].mask) |
                            (writes[i].value & writes[i].mask));
        }

        status = AppleMcaI2cWriteReg16(bus, NTASI_CS42L84_I2C_ADDRESS, writes[i].reg,
                                       value);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaJackRunPlaybackScript(PNTASI_MCA_ADAPTER Adapter,
                                              const struct ntasi_cs42l84_write *writes,
                                              size_t count)
{
    PVOID bus = AppleMcaJackBus(Adapter);
    size_t i;

    if (bus == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    if (ntasi_cs42l84_audit_playback_script(writes, count) != NTASI_CS42L84_OK) {
        return STATUS_CONTENT_BLOCKED;
    }

    for (i = 0; i < count; i++) {
        UCHAR value = writes[i].value;
        NTSTATUS status;

        if (writes[i].mask != 0xFFu) {
            UCHAR current = 0;

            status = AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                          writes[i].reg, &current, 1u);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            value = (UCHAR)((current & ~writes[i].mask) |
                            (writes[i].value & writes[i].mask));
        }

        status = AppleMcaI2cWriteReg16(bus, NTASI_CS42L84_I2C_ADDRESS, writes[i].reg,
                                       value);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaJackReadDeviceId(PNTASI_MCA_ADAPTER Adapter, ULONG *OutId)
{
    PVOID bus = AppleMcaJackBus(Adapter);
    UCHAR bytes[3] = { 0, 0, 0 };
    NTSTATUS status = STATUS_DEVICE_DOES_NOT_EXIST;
    ULONG attempt;

    if (bus == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    for (attempt = 0; attempt < NTASI_MCA_JACK_I2C_RETRIES; attempt++) {
        if (Adapter->IsT6000) {
            ULONG i;

            for (i = 0; i < RTL_NUMBER_OF(bytes); i++) {
                status = AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                              (USHORT)(NTASI_CS42L84_REG_DEVID + i),
                                              &bytes[i], 1u);
                if (!NT_SUCCESS(status)) {
                    break;
                }
            }
        } else {
            status = AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                          NTASI_CS42L84_REG_DEVID, bytes,
                                          RTL_NUMBER_OF(bytes));
        }
        if (NT_SUCCESS(status)) {
            break;
        }
        KeStallExecutionProcessor(1000);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }

    *OutId = ntasi_cs42l84_decode_devid(bytes);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ detection -- */

static VOID AppleMcaJackDetectHeadset(PNTASI_MCA_ADAPTER Adapter)
{
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    PVOID bus = AppleMcaJackBus(Adapter);
    size_t count = 0;
    UCHAR status_reg = 0;
    UCHAR plug = 0;
    bool drop_bias = false;
    enum ntasi_cs42l84_hs_type type;

    if (bus == NULL) {
        return;
    }

    if (ntasi_cs42l84_build_hs_detect_phase1(script, RTL_NUMBER_OF(script), &count) !=
        NTASI_CS42L84_OK) {
        return;
    }
    if (!NT_SUCCESS(AppleMcaJackRunScript(Adapter, script, count))) {
        return;
    }
    KeStallExecutionProcessor(NTASI_CS42L84_HS_DETECT_SETTLE_US);

    if (ntasi_cs42l84_build_hs_detect_phase2(script, RTL_NUMBER_OF(script), &count) !=
        NTASI_CS42L84_OK) {
        return;
    }
    if (!NT_SUCCESS(AppleMcaJackRunScript(Adapter, script, count))) {
        return;
    }
    KeStallExecutionProcessor(NTASI_CS42L84_HS_DETECT_SETTLE_US);

    if (!NT_SUCCESS(AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                         NTASI_CS42L84_REG_HS_DET_STATUS2,
                                         &status_reg, 1u))) {
        return;
    }

    type = ntasi_cs42l84_hs_type_from_status(status_reg, &drop_bias);

    /*
     * Re-read the tip state.  Everything above took 100 ms, and the tip's own
     * debounce means a plug that was pulled out during the dance shows up here
     * -- which invalidates the whole answer rather than merely delaying it.
     */
    if (NT_SUCCESS(AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                        NTASI_CS42L84_REG_TSRS_PLUG_STATUS, &plug,
                                        1u))) {
        if (ntasi_cs42l84_tip_state(plug) != NTASI_CS42L84_PLUG) {
            Adapter->JackTipState = ntasi_cs42l84_tip_state(plug);
            Adapter->JackHeadsetType = NTASI_CS42L84_HS_NONE;
            Adapter->Telemetry.JackHeadsetType = NTASI_CS42L84_HS_NONE;
            if (ntasi_cs42l84_build_hs_revert(script, RTL_NUMBER_OF(script), &count) ==
                NTASI_CS42L84_OK) {
                (VOID)AppleMcaJackRunScript(Adapter, script, count);
            }
            return;
        }
    }

    if (drop_bias) {
        /* Open or shorted: nothing is drawing the bias, so stop supplying it. */
        struct ntasi_cs42l84_write off;

        off.reg = NTASI_CS42L84_REG_MISC_DET_CTL;
        off.mask = NTASI_CS42L84_MISC_DET_CTL_HSBIAS_CTL_MASK;
        off.value = (UCHAR)(NTASI_CS42L84_HSBIAS_0V0
                            << NTASI_CS42L84_MISC_DET_CTL_HSBIAS_CTL_SHIFT);
        (VOID)AppleMcaJackRunScript(Adapter, &off, 1u);
    }

    Adapter->JackHeadsetType = (UCHAR)type;
    Adapter->Telemetry.JackHeadsetType = (UCHAR)type;

    /* A tip plug has been seen, so ring-sense transitions are now meaningful. */
    {
        struct ntasi_cs42l84_write unmask;

        unmask.reg = NTASI_CS42L84_REG_TSRS_PLUG_INT_MASK;
        unmask.mask = NTASI_CS42L84_TSRS_PLUG_VAL_MASK;
        unmask.value = ntasi_cs42l84_int_mask_value(false);
        (VOID)AppleMcaJackRunScript(Adapter, &unmask, 1u);
    }
}

static VOID AppleMcaJackHandleUnplug(PNTASI_MCA_ADAPTER Adapter)
{
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    size_t count = 0;

    Adapter->JackHeadsetType = NTASI_CS42L84_HS_NONE;
    Adapter->JackRingState = NTASI_CS42L84_UNPLUG;
    Adapter->Telemetry.JackHeadsetType = NTASI_CS42L84_HS_NONE;

    if (ntasi_cs42l84_build_hs_revert(script, RTL_NUMBER_OF(script), &count) ==
        NTASI_CS42L84_OK) {
        (VOID)AppleMcaJackRunScript(Adapter, script, count);
    }

    {
        struct ntasi_cs42l84_write mask;

        mask.reg = NTASI_CS42L84_REG_TSRS_PLUG_INT_MASK;
        mask.mask = NTASI_CS42L84_TSRS_PLUG_VAL_MASK;
        mask.value = ntasi_cs42l84_int_mask_value(true);
        (VOID)AppleMcaJackRunScript(Adapter, &mask, 1u);
    }
}

VOID AppleMcaJackPoll(PNTASI_MCA_ADAPTER Adapter)
{
    PVOID bus = AppleMcaJackBus(Adapter);
    UCHAR plug = 0;
    UCHAR prev_tip;
    UCHAR tip;
    UCHAR ring;
    BOOLEAN notify = FALSE;

    if (Adapter->JackLock == NULL) {
        return;
    }

    WdfWaitLockAcquire(Adapter->JackLock, NULL);
    if (!Adapter->JackReady || bus == NULL) {
        WdfWaitLockRelease(Adapter->JackLock);
        return;
    }

    if (!NT_SUCCESS(AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                         NTASI_CS42L84_REG_TSRS_PLUG_STATUS, &plug,
                                         1u))) {
        WdfWaitLockRelease(Adapter->JackLock);
        return;
    }
    Adapter->Telemetry.JackPlugStatus = plug;

    prev_tip = Adapter->JackTipState;
    tip = ntasi_cs42l84_tip_state(plug);
    ring = ntasi_cs42l84_ring_state(plug);

    if (tip != prev_tip) {
        Adapter->JackTipState = tip;
        if (tip == NTASI_CS42L84_PLUG) {
            AppleMcaJackDetectHeadset(Adapter);
        } else if (tip == NTASI_CS42L84_UNPLUG) {
            AppleMcaJackHandleUnplug(Adapter);
        }
        if ((prev_tip == NTASI_CS42L84_PLUG) != (Adapter->JackTipState == NTASI_CS42L84_PLUG)) {
            notify = TRUE;
        }
        WdfWaitLockRelease(Adapter->JackLock);
        if (notify) {
            AppleMcaAcxNotifyHeadphoneJack(Adapter);
        }
        return;
    }

    /* Tip unchanged: a ring transition on an already-inserted plug means the
     * plug finished seating, so the headset type is worth re-deriving. */
    if (ring != Adapter->JackRingState) {
        Adapter->JackRingState = ring;
        if (ring == NTASI_CS42L84_PLUG && tip == NTASI_CS42L84_PLUG) {
            AppleMcaJackDetectHeadset(Adapter);
        }
    }
    WdfWaitLockRelease(Adapter->JackLock);
}

/* ------------------------------------------------------------ bring-up --- */

NTSTATUS AppleMcaJackStart(PNTASI_MCA_ADAPTER Adapter)
{
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    PVOID bus;
    size_t count = 0;
    ULONG devid = 0;
    UCHAR revision = 0;
    UCHAR plug = 0;
    NTSTATUS status;

    if (!Adapter->CaptureResourcesPresent) {
        Adapter->Telemetry.JackStatus = STATUS_DEVICE_CONFIGURATION_ERROR;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* i2c2 has its own power domain, and it is not in the parent chain the
     * speaker path raises. */
    status = AppleMcaPmgrRaise(
        Adapter,
        Adapter->IsT6000 ? NTASI_MCA_T6000_PS_I2C2 :
        Adapter->IsT6030 ? NTASI_MCA_T6030_PS_I2C2 : NTASI_MCA_PS_I2C2);
    if (!NT_SUCCESS(status)) {
        Adapter->Telemetry.JackStatus = status;
        return status;
    }

    bus = AppleMcaJackBus(Adapter);
    if (bus == NULL) {
        Adapter->Telemetry.JackStatus = STATUS_DEVICE_NOT_READY;
        return STATUS_DEVICE_NOT_READY;
    }
    if (Adapter->IsT6000) {
        AppleMcaI2cInitializeBus(bus);
    }

    /*
     * Release reset.  The line is active-low in the sense that the driver holds
     * it at 0 to keep the part in reset; the Linux driver drives it to 1 and
     * then waits CS42L84_BOOT_TIME_US before the first transfer.
     */
    {
        ULONG jack_reset_pin = AppleMcaJackResetPin(Adapter);

        status = AppleMcaGpioSetOutputOn(Adapter, NTASI_MCA_RES_GPIO_NUB,
                                         jack_reset_pin, FALSE);
        if (!NT_SUCCESS(status)) {
            Adapter->Telemetry.JackStatus = status;
            return status;
        }
        KeStallExecutionProcessor(1000);
        status = AppleMcaGpioSetOutputOn(Adapter, NTASI_MCA_RES_GPIO_NUB,
                                         jack_reset_pin, TRUE);
        if (!NT_SUCCESS(status)) {
            Adapter->Telemetry.JackStatus = status;
            return status;
        }
    }
    KeStallExecutionProcessor(NTASI_CS42L84_BOOT_TIME_US);

    status = AppleMcaJackReadDeviceId(Adapter, &devid);
    Adapter->Telemetry.JackDeviceId = devid;
    if (!NT_SUCCESS(status)) {
        Adapter->Telemetry.JackStatus = status;
        return status;
    }
    if (devid != NTASI_CS42L84_CHIP_ID) {
        /* Something answered at 0x4b that is not a CS42L84.  Do not configure
         * it: the register map would mean something else entirely. */
        Adapter->Telemetry.JackStatus = STATUS_DEVICE_DOES_NOT_EXIST;
        return STATUS_DEVICE_DOES_NOT_EXIST;
    }

    (VOID)AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS, NTASI_CS42L84_REG_REVID,
                               &revision, 1u);
    Adapter->Telemetry.JackRevision = revision;

    if (ntasi_cs42l84_build_init_script(script, RTL_NUMBER_OF(script), &count) !=
        NTASI_CS42L84_OK) {
        Adapter->Telemetry.JackStatus = STATUS_INVALID_DEVICE_STATE;
        return STATUS_INVALID_DEVICE_STATE;
    }
    status = AppleMcaJackRunScript(Adapter, script, count);
    if (!NT_SUCCESS(status)) {
        Adapter->Telemetry.JackStatus = status;
        return status;
    }

    /* Latch the initial plug state so the first poll reports a transition only
     * if one really happened. */
    if (NT_SUCCESS(AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                        NTASI_CS42L84_REG_TSRS_PLUG_STATUS, &plug,
                                        1u))) {
        Adapter->JackTipState = ntasi_cs42l84_tip_state(plug);
        Adapter->JackRingState = ntasi_cs42l84_ring_state(plug);
        Adapter->Telemetry.JackPlugStatus = plug;
    }

    Adapter->JackReady = TRUE;
    Adapter->Telemetry.JackStatus = STATUS_SUCCESS;

    /* If something was already plugged in at boot, find out what it is. */
    if (Adapter->JackTipState == NTASI_CS42L84_PLUG) {
        AppleMcaJackDetectHeadset(Adapter);
    }

    return STATUS_SUCCESS;
}

VOID AppleMcaJackStop(PNTASI_MCA_ADAPTER Adapter)
{
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    size_t count = 0;

    if (!Adapter->JackReady) {
        return;
    }

    AppleMcaJackStopPlayback(Adapter);
    AppleMcaJackStopCapture(Adapter);

    if (ntasi_cs42l84_build_capture_stop(script, RTL_NUMBER_OF(script), &count) ==
        NTASI_CS42L84_OK) {
        (VOID)AppleMcaJackRunScript(Adapter, script, count);
    }
    if (ntasi_cs42l84_build_hs_revert(script, RTL_NUMBER_OF(script), &count) ==
        NTASI_CS42L84_OK) {
        (VOID)AppleMcaJackRunScript(Adapter, script, count);
    }

    /* Hold the codec in reset again. */
    (VOID)AppleMcaGpioSetOutputOn(Adapter, NTASI_MCA_RES_GPIO_NUB,
                                  AppleMcaJackResetPin(Adapter), FALSE);

    Adapter->JackReady = FALSE;
    Adapter->JackHeadsetType = NTASI_CS42L84_HS_NONE;
    Adapter->Telemetry.JackHeadsetType = NTASI_CS42L84_HS_NONE;
}

/* ------------------------------------------------------ the mic stream --- */

NTSTATUS AppleMcaJackStartCapture(PNTASI_MCA_ADAPTER Adapter, ULONG SampleRate,
                                  ULONG SampleWidth)
{
    const struct ntasi_mca_capture_desc *desc =
        &ntasi_mca_j414s_capture[NTASI_MCA_CAPTURE_MIC];
    struct ntasi_cs42l84_capture_params params;
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    PVOID bus = AppleMcaJackBus(Adapter);
    size_t count = 0;
    size_t split = 0;
    ULONG bclk;
    BOOLEAN started_clocks = FALSE;
    NTSTATUS status;

    if (Adapter->JackLock == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    WdfWaitLockAcquire(Adapter->JackLock, NULL);

    if (!Adapter->JackReady || !Adapter->DartInstalled || bus == NULL) {
        status = STATUS_DEVICE_NOT_READY;
        goto out_unlock;
    }
    if (Adapter->Mic.Running) {
        status = STATUS_SUCCESS;
        goto out_unlock;
    }
    if ((Adapter->JackStreamMask & 1u) != 0u && Adapter->JackActiveRate != SampleRate) {
        status = STATUS_DEVICE_BUSY;
        goto out_unlock;
    }

    bclk = SampleRate * desc->bclk_ratio;

    if (Adapter->JackStreamMask == 0u) {
        /* Cluster 2's clock tree, at the jack frontend's bclk ratio of 64. */
        status = AppleMcaClusterEnableClocks(Adapter, desc->cluster, desc->bclk_ratio,
                                             SampleRate);
        if (!NT_SUCCESS(status)) {
            goto out_unlock;
        }
        started_clocks = TRUE;

        /* Port routing for cluster 2 (clocks only; TX_DATA managed by playback). */
        {
            PVOID clusters = Adapter->Mapped[NTASI_MCA_RES_MCA_CLUSTERS];
            ULONG cl_off = ntasi_mca_cluster_offset(desc->cluster);
            uint32_t clock_sel = 0;

            if (clusters == NULL ||
                ntasi_mca_port_clock_sel(desc->cluster, &clock_sel) != NTASI_MCA_OK) {
                status = STATUS_INVALID_PARAMETER;
                goto fail_clocks;
            }
            AppleMcaWrite32(clusters, cl_off + NTASI_MCA_REG_PORT_CLOCK_SEL, clock_sel);
            AppleMcaModify32(clusters, cl_off + NTASI_MCA_REG_PORT_ENABLES,
                             NTASI_MCA_PORT_ENABLES_CLOCKS, NTASI_MCA_PORT_ENABLES_CLOCKS);
        }
    }

    if (!Adapter->Mic.Configured) {
        status = AppleMcaDmaSetupCapture(Adapter, &Adapter->Mic, desc,
                                         NTASI_MCA_MIC_PERIOD_FRAMES,
                                         NTASI_MCA_MIC_PERIODS, SampleRate);
        if (!NT_SUCCESS(status)) {
            goto fail_clocks;
        }
    } else {
        Adapter->Mic.SampleRate = SampleRate;
    }
    status = AppleMcaDmaConfigureHardware(Adapter, &Adapter->Mic);
    if (!NT_SUCCESS(status)) {
        goto fail_clocks;
    }

    RtlZeroMemory(&params, sizeof(params));
    params.sample_rate = SampleRate;
    params.sample_width = SampleWidth;
    params.bclk = bclk;
    params.pga_gain = 12u;
    params.preamp_gain = 1u;
    params.hpf_enable = true;

    if (ntasi_cs42l84_build_capture_start(&params, script, RTL_NUMBER_OF(script),
                                          &count, &split) != NTASI_CS42L84_OK) {
        status = STATUS_NOT_SUPPORTED;
        goto fail_clocks;
    }

    status = AppleMcaJackRunScript(Adapter, script, split);
    if (!NT_SUCCESS(status)) {
        goto fail_clocks;
    }

    /* Poll for PLL lock before the glitchless MCLK switch in the second half. */
    {
        ULONG waited = 0;
        UCHAR lock = 0;

        for (;;) {
            if (NT_SUCCESS(AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                                NTASI_CS42L84_REG_PLL_LOCK_STATUS,
                                                &lock, 1u)) &&
                (lock & NTASI_CS42L84_PLL_LOCK_LOCKED) != 0u) {
                break;
            }
            if (waited >= NTASI_CS42L84_PLL_LOCK_TIMEOUT_US) {
                break;
            }
            KeStallExecutionProcessor(NTASI_CS42L84_PLL_LOCK_POLL_US);
            waited += NTASI_CS42L84_PLL_LOCK_POLL_US;
        }
    }

    status = AppleMcaJackRunScript(Adapter, script + split, count - split);
    if (!NT_SUCCESS(status)) {
        goto fail_codec;
    }
    KeStallExecutionProcessor(NTASI_CS42L84_CLOCK_SWITCH_DELAY_US);

    WdfSpinLockAcquire(Adapter->CaptureLock);
    status = AppleMcaDmaStartCapture(Adapter, &Adapter->Mic);
    WdfSpinLockRelease(Adapter->CaptureLock);
    if (!NT_SUCCESS(status)) {
        goto fail_codec;
    }

    Adapter->JackStreamMask |= 2u;
    Adapter->JackActiveRate = SampleRate;
    Adapter->Telemetry.MicRunning = TRUE;
    status = STATUS_SUCCESS;
    goto out_unlock;

fail_codec:
    if (ntasi_cs42l84_build_capture_stop_ex(started_clocks, script,
                                             RTL_NUMBER_OF(script), &count) ==
        NTASI_CS42L84_OK) {
        (VOID)AppleMcaJackRunScript(Adapter, script, count);
    }
fail_clocks:
    if (started_clocks) {
        PVOID clusters = Adapter->Mapped[NTASI_MCA_RES_MCA_CLUSTERS];

        if (clusters != NULL && desc->cluster < Adapter->ClusterCount) {
            ULONG cl_off = ntasi_mca_cluster_offset(desc->cluster);

            AppleMcaModify32(clusters, cl_off + NTASI_MCA_REG_PORT_ENABLES,
                             NTASI_MCA_PORT_ENABLES_CLOCKS, 0);
        }
        AppleMcaClusterDisableClocks(Adapter, desc->cluster);
    }
out_unlock:
    WdfWaitLockRelease(Adapter->JackLock);
    return status;
}

VOID AppleMcaJackStopCapture(PNTASI_MCA_ADAPTER Adapter)
{
    const struct ntasi_mca_capture_desc *desc =
        &ntasi_mca_j414s_capture[NTASI_MCA_CAPTURE_MIC];
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    PVOID clusters = Adapter->Mapped[NTASI_MCA_RES_MCA_CLUSTERS];
    size_t count = 0;
    BOOLEAN stop_clocks;

    if (Adapter->JackLock == NULL) {
        return;
    }
    WdfWaitLockAcquire(Adapter->JackLock, NULL);

    if (!Adapter->Mic.Running) {
        WdfWaitLockRelease(Adapter->JackLock);
        return;
    }

    WdfSpinLockAcquire(Adapter->CaptureLock);
    AppleMcaDmaStopCapture(Adapter, &Adapter->Mic);
    WdfSpinLockRelease(Adapter->CaptureLock);

    Adapter->JackStreamMask &= ~2u;
    stop_clocks = (Adapter->JackStreamMask == 0u) ? TRUE : FALSE;

    if (ntasi_cs42l84_build_capture_stop_ex(stop_clocks, script,
                                             RTL_NUMBER_OF(script), &count) ==
        NTASI_CS42L84_OK) {
        (VOID)AppleMcaJackRunScript(Adapter, script, count);
    }

    if (stop_clocks) {
        if (clusters != NULL && desc->cluster < Adapter->ClusterCount) {
            ULONG cl_off = ntasi_mca_cluster_offset(desc->cluster);

            AppleMcaModify32(clusters, cl_off + NTASI_MCA_REG_PORT_ENABLES,
                             NTASI_MCA_PORT_ENABLES_CLOCKS, 0);
        }
        AppleMcaClusterDisableClocks(Adapter, desc->cluster);
        Adapter->JackActiveRate = 0u;
    }

    Adapter->Telemetry.MicRunning = FALSE;
    WdfWaitLockRelease(Adapter->JackLock);
}

/* ------------------------------------------- 3.5 mm headphone playback --- */

NTSTATUS AppleMcaJackStartPlayback(PNTASI_MCA_ADAPTER Adapter, ULONG SampleRate)
{
    const ULONG cluster = NTASI_MCA_J414S_JACK_CLUSTER;
    const ULONG bclk_ratio = NTASI_MCA_J414S_BCLK_RATIO_PRIMARY;
    struct ntasi_cs42l84_playback_params params;
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    PVOID bus = AppleMcaJackBus(Adapter);
    size_t count = 0;
    size_t split = 0;
    BOOLEAN started_clocks = FALSE;
    NTSTATUS status;

    if (Adapter->JackLock == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    WdfWaitLockAcquire(Adapter->JackLock, NULL);

    if (!Adapter->JackReady || !Adapter->DartInstalled || bus == NULL) {
        status = STATUS_DEVICE_NOT_READY;
        goto out_unlock;
    }
    if (SampleRate != NTASI_MCA_RENDER_ENDPOINT_RATE) {
        status = STATUS_NOT_SUPPORTED;
        goto out_unlock;
    }
    if (Adapter->HeadphoneRender.Running) {
        status = STATUS_SUCCESS;
        goto out_unlock;
    }
    if ((Adapter->JackStreamMask & 2u) != 0u && Adapter->JackActiveRate != SampleRate) {
        status = STATUS_DEVICE_BUSY;
        goto out_unlock;
    }

    if (Adapter->JackStreamMask == 0u) {
        status = AppleMcaClusterEnableClocks(Adapter, cluster, bclk_ratio, SampleRate);
        if (!NT_SUCCESS(status)) {
            goto out_unlock;
        }
        started_clocks = TRUE;
    }

    status = AppleMcaDmaSetupHeadphoneRender(Adapter, SampleRate);
    if (!NT_SUCCESS(status)) {
        goto fail_clocks;
    }
    status = AppleMcaDmaConfigureHeadphoneRender(Adapter);
    if (!NT_SUCCESS(status)) {
        goto fail_dma;
    }
    /* Start clocks & TXA SERDES + ADMAC ch 8 with silence before unmuting DAC. */
    status = AppleMcaDmaStartHeadphoneRender(Adapter, TRUE);
    if (!NT_SUCCESS(status)) {
        goto fail_dma;
    }

    RtlZeroMemory(&params, sizeof(params));
    params.sample_rate = SampleRate;
    params.sample_width = 32u;
    params.bclk = SampleRate * bclk_ratio;
    params.vol_l_half_db = Adapter->HeadphoneVolHalfDb[0];
    params.vol_r_half_db = Adapter->HeadphoneVolHalfDb[1];
    params.muted = (Adapter->HeadphoneMuted != FALSE);
    params.configure_clocks = (started_clocks != FALSE);

    if (ntasi_cs42l84_build_playback_start(&params, script, RTL_NUMBER_OF(script),
                                           &count, &split) != NTASI_CS42L84_OK) {
        status = STATUS_NOT_SUPPORTED;
        goto fail_stop_dma;
    }

    status = AppleMcaJackRunPlaybackScript(Adapter, script, split);
    if (!NT_SUCCESS(status)) {
        goto fail_stop_dma;
    }

    if (started_clocks) {
        ULONG waited = 0;
        UCHAR lock = 0;

        for (;;) {
            if (NT_SUCCESS(AppleMcaI2cReadReg16(bus, NTASI_CS42L84_I2C_ADDRESS,
                                                NTASI_CS42L84_REG_PLL_LOCK_STATUS,
                                                &lock, 1u)) &&
                (lock & NTASI_CS42L84_PLL_LOCK_LOCKED) != 0u) {
                break;
            }
            if (waited >= NTASI_CS42L84_PLL_LOCK_TIMEOUT_US) {
                break;
            }
            KeStallExecutionProcessor(NTASI_CS42L84_PLL_LOCK_POLL_US);
            waited += NTASI_CS42L84_PLL_LOCK_POLL_US;
        }
    }

    status = AppleMcaJackRunPlaybackScript(Adapter, script + split, count - split);
    if (!NT_SUCCESS(status)) {
        goto fail_codec;
    }
    if (started_clocks) {
        KeStallExecutionProcessor(NTASI_CS42L84_CLOCK_SWITCH_DELAY_US);
    }

    Adapter->JackStreamMask |= 1u;
    Adapter->JackActiveRate = SampleRate;
    status = STATUS_SUCCESS;
    goto out_unlock;

fail_codec:
    if (ntasi_cs42l84_build_playback_stop(started_clocks, script,
                                          RTL_NUMBER_OF(script), &count) ==
        NTASI_CS42L84_OK) {
        (VOID)AppleMcaJackRunPlaybackScript(Adapter, script, count);
    }
fail_stop_dma:
    WdfSpinLockAcquire(Adapter->CaptureLock);
    AppleMcaDmaStopHeadphoneRender(Adapter);
    WdfSpinLockRelease(Adapter->CaptureLock);
fail_dma:
    AppleMcaDmaReleaseHeadphoneRender(Adapter);
fail_clocks:
    if (started_clocks) {
        PVOID clusters = Adapter->Mapped[NTASI_MCA_RES_MCA_CLUSTERS];

        if (clusters != NULL && cluster < Adapter->ClusterCount) {
            ULONG cl_off = ntasi_mca_cluster_offset(cluster);

            AppleMcaModify32(clusters, cl_off + NTASI_MCA_REG_PORT_ENABLES,
                             NTASI_MCA_PORT_ENABLES_CLOCKS, 0u);
        }
        AppleMcaClusterDisableClocks(Adapter, cluster);
    }
out_unlock:
    WdfWaitLockRelease(Adapter->JackLock);
    return status;
}

VOID AppleMcaJackStopPlayback(PNTASI_MCA_ADAPTER Adapter)
{
    const ULONG cluster = NTASI_MCA_J414S_JACK_CLUSTER;
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    PVOID clusters = Adapter->Mapped[NTASI_MCA_RES_MCA_CLUSTERS];
    size_t count = 0;
    BOOLEAN stop_clocks;

    if (Adapter->JackLock == NULL) {
        return;
    }
    WdfWaitLockAcquire(Adapter->JackLock, NULL);

    if (!Adapter->HeadphoneRender.Configured && !Adapter->HeadphoneRender.Running &&
        (Adapter->JackStreamMask & 1u) == 0u) {
        WdfWaitLockRelease(Adapter->JackLock);
        return;
    }

    Adapter->JackStreamMask &= ~1u;
    stop_clocks = (Adapter->JackStreamMask == 0u) ? TRUE : FALSE;

    if (Adapter->JackReady) {
        if (ntasi_cs42l84_build_playback_stop(stop_clocks, script,
                                              RTL_NUMBER_OF(script), &count) ==
            NTASI_CS42L84_OK) {
            (VOID)AppleMcaJackRunPlaybackScript(Adapter, script, count);
        }
    }

    WdfSpinLockAcquire(Adapter->CaptureLock);
    AppleMcaDmaStopHeadphoneRender(Adapter);
    WdfSpinLockRelease(Adapter->CaptureLock);
    AppleMcaDmaReleaseHeadphoneRender(Adapter);

    if (stop_clocks) {
        if (clusters != NULL && cluster < Adapter->ClusterCount) {
            ULONG cl_off = ntasi_mca_cluster_offset(cluster);

            AppleMcaModify32(clusters, cl_off + NTASI_MCA_REG_PORT_ENABLES,
                             NTASI_MCA_PORT_ENABLES_CLOCKS, 0u);
        }
        AppleMcaClusterDisableClocks(Adapter, cluster);
        Adapter->JackActiveRate = 0u;
    }

    WdfWaitLockRelease(Adapter->JackLock);
}

NTSTATUS AppleMcaJackSetHeadphoneVolume(PNTASI_MCA_ADAPTER Adapter, ULONG Channel,
                                        LONG HalfDb)
{
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    size_t count = 0;
    NTSTATUS status = STATUS_SUCCESS;

    if (HalfDb < NTASI_CS42L84_DAC_VOL_MIN) {
        HalfDb = NTASI_CS42L84_DAC_VOL_MIN;
    } else if (HalfDb > NTASI_CS42L84_DAC_VOL_MAX) {
        HalfDb = NTASI_CS42L84_DAC_VOL_MAX;
    }

    if (Adapter->JackLock == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    WdfWaitLockAcquire(Adapter->JackLock, NULL);

    if (Channel == (ULONG)-1) {
        Adapter->HeadphoneVolHalfDb[0] = HalfDb;
        Adapter->HeadphoneVolHalfDb[1] = HalfDb;
    } else if (Channel < 2u) {
        Adapter->HeadphoneVolHalfDb[Channel] = HalfDb;
    } else {
        WdfWaitLockRelease(Adapter->JackLock);
        return STATUS_INVALID_PARAMETER;
    }

    if (Adapter->JackReady && (Adapter->JackStreamMask & 1u) != 0u) {
        if (ntasi_cs42l84_build_dac_volume(Adapter->HeadphoneVolHalfDb[0],
                                           Adapter->HeadphoneVolHalfDb[1], script,
                                           RTL_NUMBER_OF(script), &count) ==
            NTASI_CS42L84_OK) {
            status = AppleMcaJackRunPlaybackScript(Adapter, script, count);
        }
    }

    WdfWaitLockRelease(Adapter->JackLock);
    return status;
}

NTSTATUS AppleMcaJackSetHeadphoneMute(PNTASI_MCA_ADAPTER Adapter, BOOLEAN Muted)
{
    struct ntasi_cs42l84_write script[NTASI_CS42L84_MAX_SCRIPT];
    size_t count = 0;
    NTSTATUS status = STATUS_SUCCESS;

    if (Adapter->JackLock == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    WdfWaitLockAcquire(Adapter->JackLock, NULL);

    Adapter->HeadphoneMuted = Muted ? TRUE : FALSE;

    if (Adapter->JackReady && (Adapter->JackStreamMask & 1u) != 0u) {
        if (ntasi_cs42l84_build_dac_mute(Muted != FALSE, script,
                                         RTL_NUMBER_OF(script), &count) ==
            NTASI_CS42L84_OK) {
            status = AppleMcaJackRunPlaybackScript(Adapter, script, count);
        }
    }

    WdfWaitLockRelease(Adapter->JackLock);
    return status;
}

VOID AppleMcaJackRefillLocked(PNTASI_MCA_ADAPTER Adapter)
{
    PNTASI_MCA_RENDER ren = &Adapter->HeadphoneRender;
    ULONG64 first = 0;
    ULONG periods;
    ULONG k;

    if (!ren->Running) {
        return;
    }

    periods = AppleMcaDmaReclaimHeadphoneRender(Adapter, &first);
    if (periods == 0u) {
        if (ren->Ring.faulted) {
            AppleMcaDmaStopHeadphoneRender(Adapter);
        }
        return;
    }

    for (k = 0; k < periods; k++) {
        if (!NT_SUCCESS(AppleMcaDmaQueueHeadphoneRenderPeriod(Adapter))) {
            break;
        }
    }
}

VOID AppleMcaJackDrainLocked(PNTASI_MCA_ADAPTER Adapter)
{
    PNTASI_MCA_CAPTURE cap = &Adapter->Mic;
    ULONG64 first = 0;
    ULONG periods;
    ULONG period_bytes;
    ULONG k;

    if (!cap->Running) {
        return;
    }

    periods = AppleMcaDmaDrain(Adapter, cap, &first);
    if (periods == 0u) {
        return;
    }

    period_bytes = cap->Ring.cfg.period_bytes;

    for (k = 0; k < periods; k++) {
        uint64_t offset = 0;

        if (ntasi_mca_ring_completed_offset(&cap->Ring, first, k, &offset) !=
            NTASI_MCA_DMA_OK) {
            ntasi_mca_ring_fault(&cap->Ring);
            break;
        }
        if (offset + period_bytes > cap->BufferLength) {
            ntasi_mca_ring_fault(&cap->Ring);
            break;
        }

        AppleMcaAcxDeliverLocked(Adapter, (PUCHAR)cap->BufferVa + offset,
                                 NTASI_MCA_MIC_PERIOD_FRAMES);
    }
}
